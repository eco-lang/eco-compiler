# Issues found while recommenting the Elm files

Recorded on 24 December 2026, from the recommenting of the `.elm` files changed since v0.2.0. Nothing here has been fixed.

Small, related findings are grouped into one row. Some findings were dropped as too small to act on, such as a
benchmark branch that is never taken. The full text of each finding, with line numbers, is in the sources listed below.

## Categories

- **CONFIRMED**: seen in a run, or plain from the code with no open condition.
- **LIKELY**: the code reads as wrong and an ordinary use seems to reach it, but nobody ran it.
- **SUSPECTED**: the code looks wrong, but it is not known whether any program reaches it.
- **WEAK**: tried and not reproduced, refuted, thought unreachable, or perhaps intended.

## Priorities

- **HIGH**: silent wrong results, lost data, a security weakness, valid code that does not build, or a test that hides such faults.
- **MED**: a crash in place of an error message, wrong behaviour in less common use or on one backend, or a clearly weak test.
- **LOW**: wording, internal reports, unused code, missed optimizations, and faults only in settings that are off by default.

A priority says how bad the issue is if it is real; the category says how sure we are of that.

## Evidence

On 24 December the reproduction programs were run again with a compiler bootstrapped from the recommented source, and all
still showed their faults. `stale-importer.md`, which takes several steps, was run only with the compiler of 22 December.
Line numbers marked `~` may have moved a little. Paths of compiler files start at `compiler/src/Compiler/` unless
they name another folder.

- Reproductions: `icm-agents/workspaces/elm-doc-comments/runs/2026-12-24-since-v0.2.0/repros/`
- Findings in non-test files: `logs/` and `reviews/` in the same run folder, and `suspected-issues-orchestrator.md`
- Findings about tests: `icm-agents/workspaces/elm-doc-comments/runs/2026-12-24-since-v0.2.0-tests/findings.md`

## Counts

| | CONFIRMED | LIKELY | SUSPECTED | WEAK | Total |
|---|---|---|---|---|---|
| HIGH | 16 | 5 | 2 | 0 | 23 |
| MED | 20 | 41 | 11 | 0 | 72 |
| LOW | 19 | 37 | 18 | 11 | 85 |
| Total | 55 | 83 | 31 | 11 | 180 |

## HIGH priority at a glance

| Id | Issue | Category |
|---|---|---|
| C01 | LoopifyDropsNewFunction | CONFIRMED |
| C02 | AccessorBranchMiscompile | CONFIRMED |
| C03 | DebugLogPassedOverApplied | CONFIRMED |
| C04 | TupleInLocalLoop | CONFIRMED |
| C05 | ListBoolHeadPattern | CONFIRMED |
| C06 | KnownCtorCaseCapture | CONFIRMED |
| C07 | BoolFromBytesDecoder | CONFIRMED |
| B01 | StaleImporterReused | CONFIRMED |
| B02 | OutputOverwritesSource | CONFIRMED |
| R01 | CopyFileOntoItself | CONFIRMED |
| R02 | StyleTextInjection | CONFIRMED |
| R03 | JvmIpv6OnlyIgnored | CONFIRMED |
| T01 | MonoValidateOff | CONFIRMED |
| T02 | StringSliceReverseSpanTest | CONFIRMED |
| T03 | TestHtmlSelectorTest | CONFIRMED |
| T04 | SurvivesGCTests | CONFIRMED |
| B03 | InterruptedBuildStale | LIKELY |
| B04 | OldFingerprintsKept | LIKELY |
| B05 | SolverNoBacktracking | LIKELY |
| B06 | ArchivePathTraversal | LIKELY |
| R04 | TlsHandshakePileUp | LIKELY |
| C08 | SystemMySubRepresentation | SUSPECTED |
| C09 | FusedDecoderArgumentScope | SUSPECTED |

## C. Compiler: wrong code, failed builds and crashes

| Id | Issue | Category | Priority | Where | What is wrong |
|---|---|---|---|---|---|
| C01 | LoopifyDropsNewFunction | CONFIRMED | HIGH | `MonoOpt/InlineSimplify.elm` `paramLoopifiable` (~2211), `loopifyBody` (~2619) | Silent wrong result in the default optimized build. A tail-recursive function that passes a different function to itself keeps using the first one: `loop (\x -> x * 10) 3 5` printed 5000, must be 52. Repro: `LoopifyDropsNewFunction.elm`. |
| C02 | AccessorBranchMiscompile | CONFIRMED | HIGH | `Monomorphize/ResolveAccessorValues.elm` `joinValueInfo` (213-220) | Silent wrong result. `(if c then .f else g) r x` always calls `r.f` when `f` is a function field. By reading, the same fault arises through a `let`, in a `case` with inline leaves, inside records, and in `if c then .a else if d then .b else .a`. `VI_Unknown` should win over any known value. Repro: `AccessorBranchMiscompile.elm`. |
| C03 | DebugLogPassedOverApplied | CONFIRMED | HIGH | Kernel calls of `Debug.log` with more arguments than its arity | Silent wrong result. `Debug.log` passed as an argument, whose value is a function that is then applied, printed a large wrong number instead of 21. Through a list of tuples the compiler crashes with "Kernel signature mismatch for Elm_Kernel_Debug_log". Exact faulty function not found yet. Repro: `DebugLogPassedOverApplied.elm`. |
| C04 | TupleInLocalLoop | CONFIRMED | HIGH | `GenerateMlir/Expr.elm` `walkPromo` `MonoTailDef` arm (~7723), `generateLetSingle` (~5726) | Valid code fails to build natively with `--optimize`: a `let`-bound tuple or one-constructor value read inside a local tail-recursive function. Workaround: `{"aggPromote":false}`. Repro: `TupleInLocalLoop.elm`. |
| C05 | ListBoolHeadPattern | CONFIRMED | HIGH | `GenerateMlir/Patterns.elm` `generateMonoIndexOnHeap`; `EcoToLLVMHeap.cpp:488` `ListHeadOpLowering` | Valid code fails to build natively, in dev mode too: a pattern such as `True :: _` on a `List Bool`. JVM not tried. Repro: `ListBoolHeadPattern.elm`. |
| C06 | KnownCtorCaseCapture | CONFIRMED | HIGH | `MonoOpt/KnownCtorCase.elm` `bindFields` (~740) | The compiler crashes on valid code with `--optimize` ("lookupVar: unbound variable"): a `case` on a known constructor, with a closure in its branch that matches the same local again. The closure's captures are not updated. Repro: `KnownCtorCaseCapture.elm`. |
| C07 | BoolFromBytesDecoder | CONFIRMED | HIGH | `GenerateMlir/BytesFusion/Emit.elm` `emitJustResultWithVar`, `emitPushValueNested`, `emitApplyCall` | Valid code fails to build natively: a bytes decoder whose result is a `Bool` from a comparison ("Bool must be boxed"). Repro: `BoolFromBytesDecoder.elm`. |
| C08 | SystemMySubRepresentation | SUSPECTED | HIGH | `IR/Kernel/Visibility.elm` `managerUses` (~645); `SystemManager.cpp` `onEffectsEval`, `subMapEval` | The `eco/system:System` entry lists only `MyCmd`, but the C++ manager reads `MySub` by constructor and field. `TaggedUnions` (on by default) may therefore change the form of `MySub` when the message is a custom type whose constructors all have fields. The wrong result would be a misread message. I ran one such program (`onEmptyEventLoop` with a wrapped payload) and it was right, so either the change is prevented elsewhere or it needs another shape. |
| C09 | FusedDecoderArgumentScope | SUSPECTED | HIGH | `GenerateMlir/BytesFusion/Emit.elm` `emitApplyInPlace` | Parameters are mapped before the captures' `let`s are compiled, so a captured expression that names an outer variable with a parameter's name would read the parameter. Reachability not known. |
| C10 | NanEqualsZeroJs | CONFIRMED | MED | `GenerateJs/Expression.elm` `strictEq`, `strictNEq` | Wrong result in JavaScript output: for a NaN `Float`, `x == 0` is `True`, because it is compiled to `!x`. `x == 0.0` is right. The stock Elm compiler may do the same; not checked. Repro: `NanEqualsZeroJs.elm`. |
| C11 | PatternCheckCrash | CONFIRMED | MED | `Compile.elm` `compile`; `Nitpick/PatternMatches.elm` `specializeRowByCtor`, `specializeRowByLiteral` | JavaScript output only: a `case` that mixes a literal and a constructor pattern crashes with "Compiler bug!" instead of its type error, because the pattern check runs even after type checking failed. Repro: `PatternCheckCrash.elm`. |
| C12 | RigidLetAnnotationCrash | CONFIRMED | MED | `Type/Solve.elm` `isGeneric` | A `let` annotation that is too general crashes the compiler instead of giving a type error, and sends the user to the Elm issue tracker. Inherited from Elm 0.19.1 (issues 1839, 2295). Repro: `RigidLetAnnotationCrash.elm`. |
| C13 | NumberRecordExtensionCrash | CONFIRMED | MED | `Type/Type.elm` `termToErrorType` (~1168) | A type error that shows a record extending a `number` variable crashes the compiler. Repro: `NumberRecordExtensionCrash.elm`. |
| C14 | FusedDecodeUnderLet | SUSPECTED | MED | `GenerateMlir/Expr.elm` `tryDecodeFusionWithBindings` | `findKernelDecodeCall` looks under `let`s that are then not compiled. A bytes argument that names one of them would have no mapping. |
| C15 | ScanChainForwardRefs | SUSPECTED | MED | `GenerateMlir/Expr.elm` `scanChainForwardRefs`, `trySretLetBinding` | In a `let` chain whose only promotable binding is a call with a `$sret` worker, a closure earlier in the chain that captures the name would keep an undefined placeholder. |
| C16 | CaseRootCapture | SUSPECTED | MED | `IR/Mono/Closure.elm` `collectCaseRootTypesHelper` (~720) | `computeClosureCaptures` crashes on a name that is only the matched value of a `case` without path tests, inside a nested closure: free locals are searched in nested closures, `case` roots are not. Read by three agents. The one program I ran, with two shapes, was right. |
| C17 | AccessorPlaceholderLeft | SUSPECTED | MED | `ResolveAccessorValues.elm`; `GenerateMlir/Expr.elm` `generateExpr` | An accessor in a position with no expected type (a destructuring's body, a local tail function's body, a capture) can stay a placeholder, on which code generation crashes. |
| C18 | LssKernelResultSets | SUSPECTED | MED | `Monomorphize/Solver/LssInfer.elm` `walkExpr`, `VarKernel` arm and kernel alias arm (~1777) | Only the head arrow is written and the result counts as honest, while `Translate` also makes the later arrows unknown. A lambda set could look complete when it is not. Two agents read it the same way; the programs tried did not show it. |
| C19 | LssTailDefUntracked | SUSPECTED | MED | `Monomorphize/Solver/LssInfer.elm` `walkExpr`, local `TailDef` arm (~1806) | An untracked right-hand side is dropped, where the `Def` arm makes it unknown. Same possible effect. |
| C20 | LssContainerJoin | SUSPECTED | MED | `Monomorphize/Solver/LssInfer.elm` `joinKeyedSlots`, `flowArrowSets` | In a shape like `[ [ f ], g x ]` the element slot could read back as the complete set `{f}`. `sealSignature` prevents most such cases. |
| C21 | KnownCtorCaseScope | SUSPECTED | MED | `MonoOpt/KnownCtorCase.elm` `bindFields` | The replacement ignores rebinding inside the branch. Matters only if a name can repeat within a function at this point. |
| C22 | ClosureStageArities | SUSPECTED | MED | `MonoOpt/GlobalOptimize.elm` `closureBodyStageArities` (~1248) | A `let`-bound closure takes its later stages from its body's type even when the branches of the body are staged differently. No miscompile shown. |
| C23 | TotalFactsThatThrow | SUSPECTED | MED | `IR/Kernel/Facts.elm:857`, `:1014` | `Bytes.decodeFailure` and `Bytes.read_u32` are recorded as `Total` but both can throw, so an unused call could be deleted together with its decode failure. elm/bytes always uses the result, so no program is known to be affected. |
| C24 | PInt64Codec | CONFIRMED | LOW | `IR/Canonical.elm` `pattern_Encoder` | Pattern literals beyond 2^53 are written as 64-bit floats and can come back changed. Used only for one error message. |
| C25 | SretBranchAllocation | LIKELY | LOW | `GenerateMlir/Expr.elm` `spineResultMlirType`, `trySretCtorLeaf`; `Backend.elm` | Missed optimization: a `$sret` worker that returns a constructor from a branching body still allocates, and a promoted parameter can be rebuilt on each call. |
| C26 | MissedOptimizations | LIKELY | LOW | `CafHoist.elm` `collectChildren`, `CafCensus.elm`, `TaggedUnions.elm` `fixpoint`, `NullableMaybe.elm` `plainWords`, `NormalizeLambdaBoundaries.elm`, `EtaExpand.elm` `willExpand`, `cheapCallee`, `AbiCloning.elm` `fpName` | Each pass gives up in cases it could handle. No wrong code. |
| C27 | ListTemplateLoopify | LIKELY | LOW | `MonoOpt/ListTemplate.elm`, `InlineSimplify.elm` | Loopification ignores the template blacklist, so a tail-recursive `List` function called with a lambda may escape its template. |
| C28 | KernelFactsOther | SUSPECTED | LOW | `IR/Kernel/Facts.elm` (~557-619, 835, 1083) | `FNV.hashed` and `Dynamic.children` can return parts of their argument but have empty `resultAliases`; `FNV.value` and `Dynamic.unsafeValue` are `GcNone` though their boxed exports allocate; `MVar.put` and `read` are `GcFixed 1` but allocate two objects; many line numbers in `evidence` strings are stale. |
| C29 | PendingAccessorKernelCrash | SUSPECTED | LOW | `Monomorphize/Subst/Specialize.elm` `resolveProcessedArg` | Substitution engine only (not the default): `Debug.log "g" .name` would reach a crash, and `( Debug.log "f" f, f 1.5 )` with a local polymorphic `f` could name the wrong copy. |
| C30 | SubstEngineOther | SUSPECTED | LOW | `Monomorphize/Subst/Specialize.elm` (2075, 2204, 2707, 2930, 4469, 5425), `TypeSubst.elm` (~955) | Substitution engine only: `getDefCanonicalType` puts a tail definition's parameters in its type twice; `renameMonoDef` leaves some self references under the old name; `specializeNumberDestruct` misses names used only as a `case` root; `specializeGeneralDestruct` does not refresh its instance key; extension fields are not resolved. |
| C31 | InlineSimplifyOther | SUSPECTED | LOW | `MonoOpt/InlineSimplify.elm` (3675, 5298, 6054) | Over-applied calls give their argument `let`s the whole call's type; a dead `let` of a global whose value crashes is dropped with its crash. |
| C32 | CseScope | SUSPECTED | LOW | `MonoOpt/Cse.elm` `collect` | Bindings of recursive groups are missing from the scope map, so a merged call could be bound outside its scope. Needs general CSE, which is off by default. |
| C33 | CafDedupeRemap | SUSPECTED | LOW | `MonoOpt/CafDedupe.elm` `applyRemap`, `oneRound` | Three fields that can hold a SpecId are not repointed, and two equal constants that call `Debug.log` are merged. The pass is off by default. |
| C34 | PreMonoInlineArrowIds | SUSPECTED | LOW | `PreMono/InlineSimplify.elm` `doInline`, `rewriteNode`, `isFunctionType` | Each wrapping `let` repeats the body's arrow ids, which `mono.validate` rejects; dependencies of an inlined body are not added; an alias hides a function parameter. The pass is off by default. |
| C35 | HoleyAliases | SUSPECTED | LOW | `Fresh.elm` `copyType`; `PostSolve.elm:1173`; `SolverRoots.elm:254`; `KernelAbi.elm:301`; `KernelSetFacts.elm`; `AliasForward.elm` `arrowSpine`; `Subst/Specialize.elm` `typeContainsLambda` | Seven places handle an alias in `Holey` form wrongly: arguments are ignored or parameters are matched by name. The compiler normally makes `Filled` ones, so it is not known that any is reached. |
| C36 | FlowCheckGaps | SUSPECTED | LOW | `Monomorphize/Solver/FlowCheck.elm` | The checker can raise false alarms (local tail functions as values, `c\|` against `g\|` members) and misses differences in recursive groups and in literals. It is a check, not code generation. |
| C37 | ExprSilentFallbacks | SUSPECTED | LOW | `GenerateMlir/Expr.elm` (555, 1643, 2645, 8059, 8264, 8781); `TypeTable.elm` `addNullableType` | Several places continue silently where a crash would be safer: a missing record field becomes Unit, left-over arguments are dropped, a primitive of the wrong kind is passed on, a missing constructor becomes a unit field. |
| C38 | ArraySliceWrap | SUSPECTED | LOW | `GenerateMlir/ArraySpan.elm` `slice`; `ParserSpan.elm` `isSubString` | Index arithmetic can wrap for indices near the 64-bit limits. `slice` could then read past the array. One program with extreme indices gave the right, empty result. |
| C39 | AnalysisTailDefTypes | SUSPECTED | LOW | `Monomorphize/Analysis.elm:234` | Parameter types of a local tail function are not collected, so a custom type seen only there would have no shapes. |
| C40 | ConstrainEffectModule | SUSPECTED | LOW | `Type/Constrain/Typed/Module.elm` `checkMapHelperWithIds` | A `cmdMap` that is too specific is accepted or crashes in `isGeneric` instead of giving a type error. Only effect modules can reach it. |
| C41 | ErasedUtilsDependency | SUSPECTED | LOW | `LocalOpt/Erased/Expression.elm` `Can.Update`; `Erased/Port.elm` | A record update registers no dependency on the `Utils` kernel. A program that reaches that kernel in no other way would lack `_Utils_update`. |
| C42 | TextOutputSymbolClash | SUSPECTED | LOW | `GenerateMlir/Backend.elm` `noteSymbols`, `checkShared`; `Names.elm` `sanitizeName` | In MLIR text output a function and a kernel declaration with one symbol in two units are not reported, and one is dropped. A non-ASCII name is not a bare MLIR identifier. |
| C43 | TypedElseIfStack | SUSPECTED | LOW | `Type/Constrain/Typed/Expression.elm` `constrainExprsWithIds` | On a JavaScript host the stack use grows with the number of `else if`s. |
| C44 | KnownCtorCaseDropsArguments | WEAK | LOW | `MonoOpt/KnownCtorCase.elm` `walk` (~336) | The `let` of a known constructor is dropped together with its arguments once a `case` on it was folded, even when an argument calls `Debug.log`, so that log line is lost. I ran one program of this shape and the line was logged. |
| C45 | ReifyResidualMentions | WEAK | LOW | `GenerateMlir/BytesFusion/Reify.elm` `residualMentions` | Misses uses of an `andThen` parameter in three shapes. Three programs gave right results, so an earlier step seems to prevent it. |
| C46 | ReifyEncoderListLet | WEAK | LOW | `GenerateMlir/BytesFusion/Reify.elm` `reifyEncoderList` | A `let` around the list is not put around the writes. One program gave the right result. |
| C47 | EmitApplyArguments | WEAK | LOW | `GenerateMlir/BytesFusion/Emit.elm` `emitApplyCall`, `emitApplyPapExtend`, `emitWidthExpr` | Seem able to lose arguments or make a saturated call of a partial one. Six mapper shapes tried, none failed. Widths are added as `i32` without an overflow check. |
| C48 | RenameLocalCaseRoot | WEAK | LOW | `IR/Mono/Traverse.elm` `renameLocal` | Leaves a `case`'s matched variable under the old name. The callers seen do not depend on it. |
| C49 | InternalCheckLeftovers | WEAK | LOW | `ValidateLayout.elm:71`, `RepresentationMeets.elm:174`, `Registry.elm` `getOrCreateSpecIdExact`, `SpecState.elm` (1053, 1095, 1356), `SpecCodec.elm` (919, 1049, 1822), `StaleCheck.elm:115`, `MemberNames.elm`, `SettleInputs.elm:386`, `Engine.elm` (constructor members), `Units.elm` `plan` | Small gaps in internal checks and codecs. Each was judged unreachable, or able only to make a set wider. |

## B. Build system, packages and command line

| Id | Issue | Category | Priority | Where | What is wrong |
|---|---|---|---|---|---|
| B01 | StaleImporterReused | CONFIRMED | HIGH | `Builder/Build.elm` `recompileCachedModule` (~1342) | An outdated module is reused after two interface changes, because an unchanged recompile records `lastChange` 0. Natively the build crashed; in JavaScript output it might be silently wrong (not tried). Repro: `stale-importer.md`. |
| B02 | OutputOverwritesSource | CONFIRMED | HIGH | `Terminal/Make.elm:1453` `parseOutput`; `Terminal/Terminal/Chomp.elm` `findFlagHelp` | `eco make --output --debug A.elm B.elm` takes `A.elm` as the output name, because `--debug` is removed first and any other ending counts as an executable name. I ran it in a scratch project: `A.elm` was replaced by a 20 MB executable and the command reported success. |
| B03 | InterruptedBuildStale | LIKELY | HIGH | `Builder/Build.elm` `writeObjectsAndFinalizeCompile` (~2095) | A build stopped after a changed `.eci` is written and before `d.dat` is written loses the change, and the next build can reuse importers compiled against the older interface. Read by three agents. |
| B04 | OldFingerprintsKept | LIKELY | HIGH | `Builder/Deps/Details.elm` `writePackageArtifacts` (~1814) | Building a package against new dependency versions overwrites its artifacts but keeps the older fingerprints, so a project on the older versions reuses artifacts compiled against the newer ones. I read the code again: the fingerprint is added to the old set. |
| B05 | SolverNoBacktracking | LIKELY | HIGH | `Builder/Deps/Solver.elm` `exploreGoals` (513) | Once a package version is accepted it is never reconsidered, so "no solution" can be reported when one exists. Also, two constraints that do not overlap can merge into an empty one (`addConstraint`). I read the code again: `oneOf` does not include the recursive call. |
| B06 | ArchivePathTraversal | LIKELY | HIGH | `Builder/File.elm:255` `writeEntry` | An archive entry such as `src/../../x` passes the `src/` test and would be written outside the package folder. I found no check for `..` in the archive, download or package code. Needs a hostile archive whose hash the registry accepts. |
| B07 | ConfigHashMaxPerDef | CONFIRMED | MED | `Config.elm` `hash` (~1899) | `cse.maxPerDef` is in the configuration hash only when general CSE is on, but the default hash-only mode uses it too (`Steps.elm:1037`). Changing it alone can reuse outdated cached code. |
| B08 | LocksDoNothing | CONFIRMED | MED | `Utils/Main.elm` `lockWithFileLock`; `Builder/Stuff.elm` | The project and package cache locks lock nothing, so two builds at once are not kept apart. Known, and stated in the docstrings. |
| B09 | EmptyKernelJsHidden | LIKELY | MED | `Builder/Deps/Details.elm` `partitionResults` (1873) | The error of an empty kernel `.js` file is dropped, so the package counts as built with incomplete artifacts. |
| B10 | LocalPackageRepair | LIKELY | MED | `Builder/Deps/Details.elm` (1303, 1338) | A damaged cached copy of a local package is never repaired. A copy without its fingerprint file should crash the program. |
| B11 | LocalElmJsonWritten | LIKELY | MED | `Builder/Deps/Solver.elm` `getConstraints` | Online, a local package without `elm.json` gets the published one written into the user's own directory. |
| B12 | DuplicateExposedModule | LIKELY | MED | `Builder/Build.elm` `crawlAndCollectStatuses` (~366) | A module listed twice in "exposed-modules" is crawled twice and one crawl is not waited for, which could crash. |
| B13 | OutsideRootNameClash | LIKELY | MED | `Builder/Build.elm` `checkInside` (~1939) | An outside root with the name of a dependency or kernel module is not refused. |
| B14 | SharedTempNames | LIKELY | MED | `Terminal/Make.elm` `handleElfOutput`, `handleJarOutput`, `parseBuildDir` | Two builds at once in one build folder share a temporary file when their outputs have the same name; `--builddir=jvm` shares the folder of jar builds. |
| B15 | SlicesIntLiterals | LIKELY | MED | `GenerateMlir/Slices.elm` `int` | Two Int literals beyond 2^53 can hash alike, so an edit from one to the other could reuse old code. Only with the fragment cache, which is off by default. |
| B16 | DetailsWrittenTwice | SUSPECTED | MED | `Builder/Deps/Details.elm` `writeVerifiedArtifacts`; `Builder/Build.elm` `writeDetails` (~2300) | `d.dat` is written by the background writer and also directly. Which write finishes last was not determined. |
| B17 | ReviewBoundaries | CONFIRMED | LOW | `compiler/review/src/ReviewConfig.elm` | By reading, `EnforceBoundaries` reports a false violation for `System.IO`; one library prefix matches no module; five imports are unused. |
| B18 | PackageListedTwice | LIKELY | LOW | `Builder/Deps/Solver.elm` `addToApp`, `removeFromApp` | A package can be listed in both the indirect and the test dependencies. |
| B19 | RemoveOldCopiesTmp | LIKELY | LOW | `Builder/Deps/Details.elm` `removeOldLocalCopies` | Tests the whole path for `.tmp-`, not the folder name. |
| B20 | ZipChecks | LIKELY | LOW | `Codec/Archive/ZipReader.elm` (176, 181) | CRC-32 is not compared, and an encrypted entry is returned as its encrypted bytes without an error. |
| B21 | InitPackageSolve | LIKELY | LOW | `Terminal/Init.elm` `verifyTestDefaults` | `eco init --package` fails if the test defaults cannot be solved, though it does not use the result. |
| B22 | MVarsNotDropped | LIKELY | LOW | `Builder/Build.elm` (1636, 2573, 2791) | Some MVars are never dropped, so interfaces stay in memory. |
| B23 | ShortFlagPrefix | LIKELY | LOW | `Terminal/Terminal/Chomp.elm` `expandShortFlags` | A mistyped long flag such as `-Output` is read as `--opt-level=utput`. |
| B24 | NegativeInlineThreshold | LIKELY | LOW | `Config.elm` `clamp` | A negative inline threshold is accepted from the file but refused from the flag and the environment. |
| B25 | PathHelpers | LIKELY | LOW | `Utils/Main.elm` `fpCombine`, `fpMakeRelative`, `dirCanonicalizePath`, `writeBytesAtomicFrom` | Prefixes are compared as text (`src` against `srcgen`); a trailing dot in a name is dropped; `\foo` counts as absolute away from Windows; a failed move can be retried as a name clash. |
| B26 | EcoTestStart | LIKELY | LOW | `Terminal/Test.elm` `act`, `lookup`; `System/IO.elm` `runOrHandOver` | An empty `ECO_TEST_BIN` counts as a path; the message names the wrong place; on native Windows `eco test` ends in an error when eco-test is found; a child that cannot start gives a negative exit code and no message. |
| B27 | ApiBadRequest | LIKELY | LOW | `API/Main.elm` `getArgs` | A request that does not decode runs as a `make` of an empty path, so the caller gets an unrelated error. |
| B28 | EmbeddedExit | LIKELY | LOW | `System/Exit.elm:62` | In a native program embedded in a host, `exitWith` ends the whole host process with status 1. |

## R. Runtime, kernels and libraries

| Id | Issue | Category | Priority | Where | What is wrong |
|---|---|---|---|---|---|
| R01 | CopyFileOntoItself | CONFIRMED | HIGH | `FileSystemOps.cpp:309` `opCopyFile`; `FsOps.java` `copyBody` | `FileSystem.copyFile p p` empties the file on native and the JVM. JavaScript leaves it as it is. I ran it natively: a 20-byte file became 0 bytes and the task succeeded. The JVM was only read. Repro: `CopyFileOntoItself.elm`. |
| R02 | StyleTextInjection | CONFIRMED | HIGH | `elm-kernel/src/virtual-dom/HtmlWriter.cpp`, `HtmlWriter.java`, `Html/Dom.elm`: `rawText` | A `</` split between two adjacent text nodes of a `style` element is not escaped, so untrusted text there can close the element and inject markup. I ran it natively: the texts `a<` and `/style><b>x` came out as `<style>a</style><b>x</style>`, while the same text in one node is escaped. Elm and Java versions were only read. Repro: `StyleTextInjection.elm`. |
| R03 | JvmIpv6OnlyIgnored | CONFIRMED | HIGH | `NetOps.java` `tcpListen` (113), `udpBind` (247) | JVM: `ipv6Only = True` is ignored without an error, so a listener meant for IPv6 alone also takes IPv4 clients. The Java comment calls it documented; the docs of `ListenOptions` and `BindOptions` say the setting is obeyed. |
| R04 | TlsHandshakePileUp | LIKELY | HIGH | `Tls.js` `_Tls_listen` | JavaScript: clients that never finish a TLS handshake are not closed after the timeout, so they can use up sockets without limit. Shown in a plain Node program with the same options, not through eco. |
| R05 | FnvJsonDollar | CONFIRMED | MED | `system-kernel/src/Eco/Kernel/FNV.js` `_FNV_hashHelp` | JavaScript: a Json object with a member named `$` is hashed by member order, so equal values can be different `SeqDict` or `Kv` keys. Run in Node. |
| R06 | HashString64Constant | CONFIRMED | MED | `eco-kernel/src/eco-kernel/Hash.cpp:69` | The native starting value 1469598103934665603 lacks the last digit of the FNV constant 14695981039346656037 that the JVM uses, although the JVM file says the two agree to the bit. No caller in the compiler was found. |
| R07 | TensorCastRounding | CONFIRMED | MED | `experimental-kernel/src/Eco/Kernel/Tensor.js` `_Tensor_cast` | JavaScript: a cast from I64 to F32 rounds twice, so results can differ from native and the JVM, though identical bits are promised. Both conversions were run. |
| R08 | DynamicErrorLocation | CONFIRMED | MED | `Monomorphize/DynamicTypes.elm:475` `isEcoSystem` | Tests for eco/system, but `Dynamic` is in eco/experimental, so an error about a bad witness names the package's own code and never the user's. Read by three agents. The three `DynamicWitness*ErrorTest` files do not notice. |
| R09 | RedirectChunkedBody | LIKELY | MED | `HttpTransfer.cpp` `buildHeaderList`; `HttpTransfer.java:613` | After a 301, 302 or 303 of a request with a stream body, the next request announces a chunked body and sends none, so it can hang until the timeout. The libcurl behaviour was run. |
| R10 | RepeatedHeadersLost | LIKELY | MED | `HttpExports.cpp:291`; `HttpKernel.java` `buildHeadersDict` | elm/http keeps only the last of a repeated response header, such as `Set-Cookie`. JavaScript joins them. |
| R11 | TlsCertificateProblem | LIKELY | MED | `Socket/Tls.elm` `certificateProblem` | Any code containing `_CERT` counts as a rejected server certificate, also when the server asks for a client certificate, so the program gets the wrong reason. |
| R12 | JvmSniDropped | LIKELY | MED | `TlsTransport.java` `clientFactory` | A server name with an underscore or a trailing dot is sent without SNI, silently. |
| R13 | EncryptedKeyPrompt | LIKELY | MED | `TlsContext.cpp` `buildTlsServerConfig` | An encrypted private key may make OpenSSL ask for the pass phrase on the terminal and block a worker thread. |
| R14 | JvmUploadBlocked | LIKELY | MED | `CurlEasy.java` `send`; `HttpTransfer.cpp` `readCb`, `runTransfer` | JVM: a blocked upload is not ended by the timeout, and an early answer is not seen until the body is sent. Native: an early answer waits for the next value, and the timeout can be posted late. |
| R15 | WsUpgradeBody | LIKELY | MED | `HttpServer.js` `_HttpServer_onUpgrade` | JavaScript: a body on an upgrade request is not checked against `maxBodySize`, and its bytes are passed on as WebSocket data. |
| R16 | H2StatusAndHeaders | LIKELY | MED | `HttpServer.js` `_HttpServer_writeH2` | JavaScript, HTTP/2: a status from 600 to 999 or an `http2-settings` header gives an empty 500 (the header case was run in Node); a 205 with a body loses the body. |
| R17 | UpgradeHoldLeaks | LIKELY | MED | `HttpUpgrade.cpp` `httpServerTakeUpgradeBody` | Native: an HTTP/2 upgrade taken and never answered keeps its hold after the connection is gone, so the program may never end. |
| R18 | CloseServerEarly | LIKELY | MED | `ListenerHandler.java` `closeNow` | JVM: `closeServer` can complete before the port is free. |
| R19 | JsCancelRead | LIKELY | MED | `HttpStream.js` `_HttpStream_downloadChannel`; `WebSocket.js` | JavaScript: killing a task that waits for body data keeps the program running until data or the end arrives. |
| R20 | WsSilentSubscription | LIKELY | MED | `WsManager.cpp`, `WsManager.java` `reconcile` | A subscription whose reader could not attach is tried again only at a later update, so it may stay silent. JavaScript retries. |
| R21 | ReadLineLosesChunk | LIKELY | MED | `system-kernel/src/Stream.elm` `readLine` | On an in-memory stream the whole last chunk can be lost. The docstring already says so. |
| R22 | NamedPipeReadJs | LIKELY | MED | `FileSystem.js` `readFileStream` | JavaScript: reading a named pipe as a stream fails with `ESPIPE`. |
| R23 | JvmPathInsteadOfHandle | LIKELY | MED | `FsOps.java` `fstat`, `fchmod`, `fchown`, `futimes` | JVM: these act on the path and not on the open file, so they can change another file after a rename. |
| R24 | JvmReadLimit | LIKELY | MED | `FsOps.java` `readFromOffset`, `setLength` | JVM: a read of more than 2,147,483,631 bytes succeeds with a cut-off result; `truncate` moves the file position, unlike the other hosts. |
| R25 | ChangeTimesJs | LIKELY | MED | `FileSystem.js` `_FileSystem_utimes` | JavaScript: a time before 1970 silently sets the current time. |
| R26 | MulticastNull | LIKELY | MED | `UdpHandler.java` `changeMembership`; `Socket.js` `_Socket_scopeName` | JVM: joining an IPv4 group with no usable interface can throw on the reactor thread. JavaScript: an unknown interface index can join on the default interface. |
| R27 | WsDoubleClose | LIKELY | MED | `WebSocket.js` `failWith`, `checkPause`, `_WebSocket_park`, `closeFrameWritten` | JavaScript: a second Close frame can be sent; a client that leaves during a parked handshake is not noticed; a write error of the Close frame is ignored. On all hosts a `close` while 1 MiB of messages waits ends as `Abnormal` after 30 seconds. |
| R28 | TensorInverseOverflow | LIKELY | MED | `Tensor.java` `inverseGaussJordan` | JVM: the working array size overflows from n = 32768. |
| R29 | DynamicInspectHashed | LIKELY | MED | `experimental-kernel/src/Dynamic.elm` `inspect` | A `Hashed` record inspects as `SCustom ""` and a hashed Int loses its value; `describe` disagrees with `inspect`. |
| R30 | JsonAutoHashedMaybe | LIKELY | MED | `JsonMapping.cpp`, `JsonMapping.java` `bracketsPayload` | `Just (Hash.hashed Nothing)` and `Nothing` look to have the same JSON, `null`. |
| R31 | EcoTestFilter | LIKELY | MED | `eco-test/package/src/Eco/Test/Worker.elm` `filterRunners`, `findRunners`; `ReportJson.cpp`, `ReportExercism.cpp` | With `--filter`, the failure for duplicate test names disappears with the tests. A wholly skipped test counts as filtered out, so the use of `Test.skip` does not show. A filter that matches nothing exits with 2 while the JSON report says 0 failures and Exercism says "pass". |
| R32 | LookupMappedAddress | CONFIRMED | LOW | `NetOps.java` `lookup` | JVM: an IPv4-mapped literal gives the IPv4 address; native and Node keep it. |
| R33 | PopCountJs | CONFIRMED | LOW | `Bitmap.js` `_Bitmap_popCount32` | JavaScript: miscounts an argument beyond 2^53. Run in Node. Nothing in the package calls it. |
| R34 | HashJsComment | CONFIRMED | LOW | `eco-kernel/src/Eco/Kernel/Hash.js` | Products can exceed 2^53, so its comment that every intermediate is exact is false. Checked in Node. |
| R35 | TensorMaxSpike | CONFIRMED | LOW | `spikes/tensor-max/` | A failed load of MAX is kept for the life of the process; each run writes a timing line to stderr; `build.sh` says a JavaScript build crashes the compiler. |
| R36 | WindowsKernels | LIKELY | LOW | `ChildProcess.cpp` `killJob`, `Child.java` `jdkErrno`, `ChildProcess.js`, `Udp.cpp` | Windows only: a child is not stopped at its time or output limit; error numbers are read as Unix ones; `/bin/sh` is the default shell; UDP gives ENOSYS, not ENOTSUP. |
| R37 | MacOsKernels | LIKELY | LOW | `NetAddr.java:24`, `Terminal.java` `isatty`, `TlsConfig.java` | JVM off Linux: the Unix socket path limit is wrong for macOS; one terminal answer serves all three streams; Debian's certificate paths are used everywhere. |
| R38 | TerminalJs | LIKELY | LOW | `Terminal.js` `_Terminal_attachResizeListener`, `_Terminal_setStdInRawMode` | JavaScript: `onResize` can deliver the previous size; raw mode stays on after some signals. |
| R39 | SmallKernelDifferences | LIKELY | LOW | `Http1.hpp`, `Socket.cpp` `tcpListenOn`, `HttpServer.js` `_HttpServer_start`, `HttpStream.js` `_HttpStream_startHop`, `NetOps.java` `permissions`, `TlsTransport.java` `cipherName`, `JsArray` out-of-range indices, `GC.java`, `GC.js`, `ChildProcess` (script without `#!`), `Spawn.cpp` | Small differences between the backends in error codes, defaults, names and counters. |
| R40 | CrashMessageNul | LIKELY | LOW | `Crash.cpp:22`, `Crash.java`, `Crash.js` | A crash message is cut at its first NUL on native and the JVM. In JavaScript without `process`, `crash` returns and the program goes on. |
| R41 | Utf8DecodeJs | LIKELY | LOW | `Codec/Utf8.elm` `decode`; `Builder/File.elm:205` | JavaScript: most invalid UTF-8 is misread and not replaced by U+FFFD, as is promised. |
| R42 | XmlEncodeNonCharacters | LIKELY | LOW | `Vendor/XmlEncode.elm` `escapeChar`; `eco-test/src/Report.cpp` | U+FFFE and U+FFFF pass through, which XML 1.0 does not allow. The Elm file is vendored. |
| R43 | HashSlotRace | SUSPECTED | LOW | `runtime/src/allocator/NurseryTenure.cpp` `copyObjectForTenure` | The hash slot of a Custom or Record is copied without an atomic load while the program may write it. Formally a data race; harmless unless a 32-bit copy tears. |
| R44 | NodeAddonDottedName | SUSPECTED | LOW | `eco_node_addon.cpp` | A dotted root module gives `Elm["A.B"]`, where Elm's own output is thought to give `Elm.A.B`. |
| R45 | CancelReadableClosed | WEAK | LOW | `Stream.elm` `cancelReadable`; `Stream/Internal.elm` `decodeReason` | A connection failure that no read has met becomes a plain `Closed`, and a cancel text beginning with a control character is misread. May be intended. |
| R46 | WsPongDeadline | WEAK | LOW | `WebSocket.js` `checkPause` (1460, 1508) | The 30 second default is missing when resuming, and a loop variable is captured. The second agent judged the first harmless. |
| R47 | HandshakeVersionSign | WEAK | LOW | `WebSocket/Internal/Handshake.elm` `atLeastHttp11` | Accepts `"+1.1"`. Harmless when the version comes from an HTTP parser. |

## D. Error messages, parsing and diagnostics

| Id | Issue | Category | Priority | Where | What is wrong |
|---|---|---|---|---|---|
| D01 | ErrorTypeSharedName | CONFIRMED | MED | `Type/Type.elm` `toErrorType` (~963) | Two unrelated type variables can get the same name in one error message. Repro: `ErrorTypeSharedName.elm`. |
| D02 | PortOrEffectFirst | CONFIRMED | MED | `Parse/Module.elm` `chompHeader` | In a file without a header, a valid first definition named `effect` is refused as a bad module declaration. I ran it. By reading, a port as the first declaration gets a wrong message too. Repro: `PortOrEffectFirst.elm`. |
| D03 | ExposedTypeClash | LIKELY | MED | `Canonicalize/Environment/Foreign.elm` `addExposedValue` | An explicitly exposed type or operator silently replaces one from another import, where a value would be reported as ambiguous. |
| D04 | FormatterLosesComments | LIKELY | MED | `Parse/Expression.elm` (631-656, 707) | Comments before a negated argument, and between an operator and a final `let`, `case`, `if` or lambda, are dropped, so a formatter built on this parser would lose them. |
| D05 | RedundantEscapedLiteral | CONFIRMED | LOW | `Nitpick/PatternMatches.elm` `specializeRowByLiteral` | A branch `'\u{0041}'` after `'A'` is not reported as redundant. I ran it: the program compiles. Repro: `RedundantEscapedLiteral.elm`. |
| D06 | SuggestionOrder | CONFIRMED | LOW | `Canonicalize/Error.elm:685`; `Builder/Build.elm` `toImportErrors` | Suggestions for a missing exposed name are sorted by closeness to the module's name, and missing modules are offered as suggestions. |
| D07 | MessageWording | CONFIRMED | LOW | `Builder/Reporting/Exit.elm`, `Canonicalize/Error.elm`, `Parse/Error.elm`, `Terminal/Main.elm`, `LocalOpt/Error.elm`, `WebSocket.elm`, `Registry.elm`, `JsonAuto.js` | Text shown to users: `elm ...` commands where the tool is `eco`; the Elm issue tracker's address; a JS report for native, MLIR and jar output; "it came back as 0"; "I downloaded" after a failed download; `--output` help without `.jar`; "native only" for things the JVM has; the misspellings "modifing", "delared", "hexidecimal". |
| D08 | InternalIdsInMessages | CONFIRMED | LOW | Crash and error texts in `Canonicalize/Error.elm`, `Pipeline/Steps.elm`, `GenerateMlir/*`, `Solver/*` | Messages show internal rule ids and plan paths, or name modules that do not exist (`MonoSolver`). |
| D09 | WindowsAsciiAndNo | CONFIRMED | LOW | `Builder/Reporting.elm` | `isWindows` is always `False`, so the ASCII marks are never used; `N` is not accepted as "no". |
| D10 | DuplicateInfix | LIKELY | LOW | `Canonicalize/Module.elm` `canonicalizeWith` | Two `infix` declarations of one operator give no error. Only kernel packages can declare them. |
| D11 | NumberThenLetter | LIKELY | LOW | `Parse/Number.elm:422` | `1e5x` is read as `1e5` and `x`, while `1.5x` is an error. |
| D12 | ParseErrorPlacement | LIKELY | LOW | `Parse/Error.elm` (1674, 2469, 5157, 5505), `Parse/Kernel.elm` | Highlights and column hints are off by one, and some symbols get the wrong report. Ten or so reports can never be reached. |
| D13 | WatchdogAdvice | LIKELY | LOW | `IR/Mono/Registry.elm` `watchdogAdvice` | Points to a report that a build stopped by the limit probably does not print. |
| D14 | CensusCounts | LIKELY | LOW | `CtorCensus.elm`, `CafCensus.elm`, `ConstThunks.elm`, `CseCensus.elm`, `LiftClosedArgs.elm`, `EraseWrappers.elm`, `Engine.elm`, `LoopCheck.elm`, `Generate.elm`, `AssignMVarIds.elm`, `NamesDump.elm`, `AbiCloning.elm` | Counts or labels in optional internal reports are wrong or incomplete. |

## T. Tests that do not check what they claim

| Id | Issue | Category | Priority | Where | What is wrong |
|---|---|---|---|---|---|
| T01 | MonoValidateOff | CONFIRMED | HIGH | `compiler/tests/TestLogic/TestPipeline.elm`; `Config.default` | `mono.validate` is off in every compiler test, so `checkMinted`, `checkLayout`, `checkPruned` and `checkClosureStaging` return without checking. Turning it on may expose existing failures. |
| T02 | StringSliceReverseSpanTest | CONFIRMED | HIGH | `test/` `StringSliceReverseSpanTest.elm` | Has no CHECK lines and no expected output, so its results are compared with nothing. |
| T03 | TestHtmlSelectorTest | CONFIRMED | HIGH | `TestHtmlSelectorTest.elm` | All ten expected lines are the same input error, so no selector is ever matched. Fix: put `class` and `className` on separate elements and record again. |
| T04 | SurvivesGCTests | CONFIRMED | HIGH | `BytesEncoderSurvivesGCTest.elm`, `BytesEncoderFloatSurvivesGCTest.elm` | The allocation burst runs after the encoding, so nothing has to survive a collection. |
| T05 | TypeTableUniqueness | CONFIRMED | MED | `TypeTableUniqueness.elm` | Checks MLIR that holds no type table. `runToMlirTable` would give it one. |
| T06 | SeqDictTests | CONFIRMED | MED | `SeqDictChurnTest`, `SeqDictCompactionTest`, `SeqDictModel`, `SeqDictEqualityTest`, `SeqDictKeyKindsTest`, `SeqDictShapeTest` | Compaction happens only in `churnToEmpty`; the "different trees" keys have the same tree; `keyFor` always uses one order; `updateReads` and `diffReads` drop their `==` results; `ECO_SEQDICT_VALIDATE=1` checks only operands of `==`. |
| T07 | RopeTests | CONFIRMED | MED | `StringAffixTest`, `StringCaseTest`, `StringConsTest`, `ParserRopeAlternationTest`, `RopeAffixDescentTest` | The first three make no rope on any backend. The parser test parses none natively (it needs an operand of 16 Ki units or more). The descent test walks the tree in 1 of 52 searches. |
| T08 | BytesFusedOpsOnSliceTest | CONFIRMED | MED | `BytesFusedOpsOnSliceTest.elm` | The slice has offset 0, so ignoring an offset would pass, and its decoder is not fused. |
| T09 | DynamicWitnessTestsMissLocation | CONFIRMED | MED | `DynamicWitness{Cmd,Var,Function}ErrorTest.elm` | Check only the title and the reason, so they miss the wrong location (`DynamicErrorLocation`). |
| T10 | ChecksThatCannotFail | CONFIRMED | MED | `MonoLayoutIntegrity.collectTupleArityChecks`; True/False half of `BooleanConstants` | Can never report anything. |
| T11 | PipelineScriptGaps | CONFIRMED | MED | `test/scripts/check-test-pipeline-production.sh` | `FORBIDDEN` omits `EraseWrappers`, `KnownCtorCase`, `TypedDebugValues` and `TypedKernelValues`. |
| T12 | RopeTestsNativeOnly | LIKELY | MED | `UnconsFormsTest`, `OneUnitStringTest`, `StringSpanSliceReverseTest`, `StringRopeLeavesTest`, `StringTemplateGcTest`, `ListCursorLookaheadTest` | Their strings or lists are flat natively, or the path meant is only seen in the MLIR and never run; two compare `String.foldr` with itself. |
| T13 | ChecksWithNothingToCheck | LIKELY | MED | `PatternsWideFieldProjectionTest.checkRecordFieldProjection`; `MonoGraphIntegrity.expectSpecRegistryComplete`; `NodeVarConstrained`; `PostSolvePlaceholderVarsTest`; `LssInstanceQualTest` test 8 | Always pass, or have an empty input for part of what they check. |
| T14 | WeakAssertions | LIKELY | MED | `SystemExitTaskAfterWriteTest`, `MsgFloatTimeSubMapTest`, `TemplatePapOrderTest`, `MarkdownTestHtmlQueryTest`, `TestHtmlEventTest`, `PortBytesLentTest`, `PortCustomEchoTest` | A wrong result could pass: `line 1` also matches `line 10`, order cannot be seen, `Query.each` passes on an empty list, and the like. |
| T15 | TestsPassWithoutTheirRule | LIKELY | MED | `IfResultTypeTest`, `ExpressionTest` (control), `EraseWrappersTest`, `RepresentationMeetsTest`, `LambdaArgOrderTest`, `LssHonestSourcesPipelineTest`, `LssTailCallArgFlowTest`, `KernelVariantSelectionTest` | Would pass without the compiler rule they are named for, or accept other answers. |
| T16 | PossibleFalseViolation | LIKELY | MED | `MonoCaseBranchResultType.checkHonestJoinStaging`; `ProjectionContainerType` | Can report correct code: one looks through a closure the compiler does not, the other keeps one type per name for a whole function. Not seen to happen. |
| T17 | UntestedPasses | LIKELY | MED | `PreMonoInlineTest`, `RaiseProbe`; `CovPreMonoCases`; `ReprPassesTest` | Target settings that are off by default and that nothing under `test/` turns on, or are not reached under the default configuration. |
| T18 | JsLinesCheckNothing | CONFIRMED | LOW | `DynamicInspectTest`, `DynamicRoundTripTest`, `DynamicJsonEqualityTest` | On JavaScript several lines log a literal `True`. Perhaps on purpose. |
| T19 | TestLabels | CONFIRMED | LOW | About 45 test files | Descriptions that are false, promise too much, or cite plan paths, finding ids and history. Listed by batch in the findings file. |
| T20 | TestLeftovers | CONFIRMED | LOW | `runToMonoNoPreMono`, `runToMlirNoPreMono`, `CacheEditB.mlir`, `FunctionParameterSetShapesTest`, `RootStackJsonKeyValueTest`, `ListMapTemplateGlobalHofTaintTest` | Unused helpers, code, imports and a built file nothing reads, and a file name that refers to a module that is gone. |
| T21 | UntestedCases | LIKELY | LOW | `Int64Test`, `UnitsTest`, `HashedSpineTest`, `HashedDictTest`, `HashedSetTest`, `SretCtorTest`, `JoinThreadTest`, `HandshakeTest`, `AddressTest`, `MainTest`, `MakeSettingFlagsTest`, `ExposedTypesTest`, `InlineSimplifyNamesTest`, `FileSpecialFilesTest`, `DirectCallKernels`, `DecodeStringStrictFusedTest`, `BytesLoopFusionShapesTest` | Each leaves a case untested that its name suggests. Details in the findings file. |
| T22 | DecodeFallbackPasses | LIKELY | LOW | `ConfigCompilerSwitchesTest.decode`, `InfiniteFloatLiteralTest`, `LambdaHoldersTest`, Tensor helper `t`, `case_overflow` in `run-supervisor-tests.py` | A failure of the setup itself passes. |
| T23 | OverlappingChecks | LIKELY | LOW | `MonoNumericResolution` and `MonoTypeShape`; `CaseScrutineeType` and `CaseKindScrutinee`; `PostPruneGraphClosed`; `TypedErasedCheckingParity` | Repeat each other, or share the code they are meant to check. |
| T24 | SourceFactsAliasCtor | LIKELY | LOW | `SourceFacts.aliasCtor` | Predicts no clash for an alias with a comment inside parentheses, where the compiler reports one. |
| T25 | GetBindersGap | WEAK | LOW | `SourceFacts.getBinders` | Refuted: the compiler rejects such shadowing. |
| T26 | StringEqFormsRopes | WEAK | LOW | `StringEqFormsTest.elm` | Refuted: it does compare native ropes. |

## E. Benchmarks and examples

| Id | Issue | Category | Priority | Where | What is wrong |
|---|---|---|---|---|---|
| E01 | BenchExitCode | LIKELY | MED | `examples/benchmarks/src/Bench.elm` | A failed check prints `WRONG` but the program exits with 0, and a check that fails only in a warm-up run is not reported. |
| E02 | BenchNotMeasuringTarget | LIKELY | MED | `StringInPlace.elm:59`, `StringCompare.elm:81`, `StringSpans.elm` `benchFoldCons`, `ArrayRead.elm`, `TypeKeys.elm` `benchDictLongKey`, `StringSearch.elm` | Hardly measure what they are named for: a slice computed once, a long prefix never read, ropes where flat strings were meant, no read from an array tail. |
| E03 | WsEchoServerLostMessage | LIKELY | MED | `examples/system/src/WsEchoServer.elm` `fail` | The message and `exitWithCode 1` are in one batch, so the error text can be lost. Readers will copy this. |
| E04 | BenchEdgeSizes | LIKELY | LOW | `KernelCallbacks`, `SeqLargeKeys`, `StringCompare`, `DirectCallKernels`, `PairKeys`, `JsonCoords`, `HashCons`, `ArrayCallbacks`, `FlatArrayCallbacks`, `SeqDictKeys` | Give a false failure at sizes the driver does not use, such as 0 or multiples of 7919. |
| E05 | BenchTextsAndWork | LIKELY | LOW | `Bench.elm` (284, 320, 338, 399), `README.md:119`, `SeqSetOps.elm:162`, `ListSpans.elm`, `ElmBench.elm`, `HotLambda` | False descriptions ("all in the tail", word counts), repeated identical work, unused options, workloads missing from `ElmBench`. |
| E06 | PortBench | LIKELY | LOW | `benchmarks/ports/src/PortBench.elm` (235, 283) | A misspelt workload name makes the host wait for ever, and a blob with changed bytes counts as `ok`. |
| E07 | ExampleDetails | LIKELY | LOW | `examples/system/src/` `Cat`, `Ls`, `HttpEcho`, `TcpEcho`, `UdpEcho`, `TlsGet`, `WsChat`, `WsClient`; `examples/cpp-ports/src/vault.cpp`; `docs/getting-started.md` | Bad arguments silently give defaults, some failures name the wrong cause or end as a success, and the guide names a file that does not exist in that folder. |

## S. False or outdated comments and documents that remain

| Id | Issue | Category | Priority | Where | What is wrong |
|---|---|---|---|---|---|
| S01 | DocstringsOutsideList | CONFIRMED | MED | `IR/Typed/TypeVars.elm`, `Type/Unify.elm` (`Answer`), `Type/KernelIntrinsics.elm`, `Monomorphize/State.elm` (`SchemeInfo`), `System/Crash.elm`, `Type/State/IO.elm`, `eco-kernel/src/Eco/MVar.elm` | Elm files outside the recommented list whose docstrings still make false claims. |
| S02 | TestDocstringsOutsideList | CONFIRMED | LOW | `MonoNumericResolutionTest`, `MonoVarGlobalArityConsistencyTest`, `NoCEcoValueInUserFunctionsTest`, `PackageCompilationTest`, `UnboxedBitmapTest`, `EngineSpecWatchdogTest`, `LambdaIdUniquenessTest`, `PostSolveNodeTypeGroundedTest`, `ClosureSpecKeyConsistencyTest`, `PostInlinePruneTest`, `PostPruneGraphClosedTest`, `SyntheticPlaceholderCases`, `JsArraySource` | The same, for test files outside the list. |
| S03 | CppAndJavaComments | CONFIRMED | LOW | `EcoArithOps.td:1039`, `EcoStringOps.td:190`, `EcoSpanOps.td`, `EcoProgramModule.h`, `TypeInfo.hpp`, `RuntimeExports.h` (`eco_cons_head_i64`), `Terminal.hpp`, `Udp.hpp`, `KernelHelpers.hpp`, `HtmlWriter.cpp` (`rawText`), `NativeDriver.js`, `Http1.hpp`, `Hash.*`, `EcoCompareCaseRewrite.cpp:176` | Comments, and one written type name, that the code contradicts. |
| S04 | Documents | CONFIRMED | LOW | `docs/options.md:63` (says version 0.1.1), `system-kernel/README.md:65`, `experimental-kernel/README.md`, `eco-test/package/README.md:7`, `test/scripts` and `scripts/check-kernel-opaque.py` headers | Outdated or too broad statements. |
| S05 | CatalogueLabels | CONFIRMED | LOW | `CallInfoComplete`, `TestPipeline.elm`, `design_docs/invariants.csv` | Test labels and catalogue rows disagree: GOPT_012, 013 and 015 do not match, CGEN_109 should be CGEN_114, and some named test functions do not exist. |
| S06 | CommentsNotReviewedAgain | CONFIRMED | LOW | 39 non-test files, listed in `unresolved-notes.md` | The last corrections after a third review were applied but not read by another agent. No fault is known. |

## X. Unused code and duplicates

| Id | Issue | Category | Priority | Where | What is wrong |
|---|---|---|---|---|---|
| X01 | UnusedCode | LIKELY | LOW | `GenerateMlir/Backend.elm` (`firstDescs`, `descCopies`), `Lambdas.elm` (`pendingFuncOps`), `Functions.elm` (four bindings), `Context.elm` (`evaluatorBoxesAll`), `Expr.elm` (`newVars`), `Store.elm` (`encodePack`), `NamesDump.elm`, `Cse.elm` (`Occ.cost`), `Borrow/Sig.elm` (`shape`), `BodyHash.elm`, `Details.elm` (`i.dat`, `o.dat`), `Chomp.elm` completion, `SeqSet.elm` (`orderedEquals`), `Stream/Internal.elm` (`encodeFailure`), `TypeSubst.elm` (`numberVarKeys`) | Written or defined but never read. The `i.dat` and `o.dat` files are written on each build. |
| X02 | DuplicateHelpers | LIKELY | LOW | `LocalOpt/Erased/Module.elm`, `LocalOpt/Typed/Module.elm`, `GlobalOptimize.elm`, `Solver/Translate.elm`, `Solver/Engine.elm` | Pairs of functions with the same body, such as `defToName` and `toName`. |
| X03 | CodeGrowth | LIKELY | LOW | `GenerateMlir/TailRec.elm` `compileCaseChainStep`; `Functions.elm` `generateClosureFunc` | Nested `case` chains repeat the failure code for each test, and a promoted function's plain body is compiled and dropped. |
