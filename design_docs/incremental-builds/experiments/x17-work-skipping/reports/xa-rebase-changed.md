# Files of `p/src` that differ from `/work/compiler/src`

Source of `/work` as of its last change on 2026-12-28 21:50, copied at 23:03 or shortly before, compared again on 12-29 at 00:41: no difference.

| File | Lines | What for |
|---|---|---|
| `Builder/Deps/Details.elm` | +13 -1 | `hashTypedObjects`: one hash of all package artefacts, for the end-early check 1 |
| `Builder/File.elm` | +6 -1 | exports `readRaw` (the kept output) |
| `Builder/Generate.elm` | +331 -21 | calls `Partial.store` / `Partial.skip` between monomorphization and representation; the two end-early checks and the kept output; reads and writes the prototype's state entries; switches count only with `incremental` on; timing probes |
| `Compiler/Config.elm` | +5 -1 | `test.pm`, `test.load` |
| `Compiler/GenerateMlir/Backend.elm` | +89 -1 | `streamSkip`: generates the changed units, replays the others by their stored key; keeps `SpecFacts` in `Prepared` |
| `Compiler/GenerateMlir/ConstThunks.elm` | +44 -1 | `reduced`: what a thunk decision hangs on |
| `Compiler/GenerateMlir/Decide.elm` | new, 529 | rule 1: choice of `$sret`, `$psplit`, constant thunks per spec, and settling it again only where an edit reaches |
| `Compiler/GenerateMlir/HashedSpine.elm` | +3 -1 | returns the group that decides the `$hashed` workers |
| `Compiler/GenerateMlir/ParamSplit.elm` | +31 -1 | the same for `$psplit` |
| `Compiler/GenerateMlir/Slices.elm` | +25 -12 | returns the slice, direct names and seen names of each spec; `shallowHash`; the executable hash is out of the stamp and the prototype switches out of the config hash |
| `Compiler/GenerateMlir/StructReturn.elm` | +31 -1 | the same for `$sret` |
| `Compiler/GenerateMlir/Units.elm` | +20 -1 | `unitGiven`: the unit of one spec from given bucket counts |
| `Compiler/IR/Mono.elm` | +7 -2 | exports `specKeyMapFoldUnordered` |
| `Compiler/MonoOpt/AbiCloning.elm` | +152 -47 | index and stamping apart; `indexAndOthers` says which specs outside the home a row hangs on |
| `Compiler/MonoOpt/GlobalOptimize.elm` | +6 -1 | exports three of its passes |
| `Compiler/MonoOpt/InlineSimplify.elm` | +45 -8 | takes a given call graph; views of some specs only; always records who was copied into whom |
| `Compiler/MonoOpt/LambdaHome.elm` | +126 -3 | NEW with the rebase: `planOf` (homes of the whole program before the representation) and `restandard` (makes `_std` specs from the rewritten holder) |
| `Compiler/Monomorphize/Contribution.elm` | +21 -1 | closures of a node, `mapRefs` uses |
| `Compiler/Monomorphize/Prune.elm` | +54 -38 | pruning in steps, node closing only where asked, custom types from stored lists |
| `Compiler/Monomorphize/RepresentationMeets.elm` | +29 -24 | `meetsAt`: the meets of one spec (now used for the two-forms check) |
| `Compiler/Monomorphize/Solver/MemberNames.elm` | +155 -10 | naming in steps, with known hashes (`fastTables`, `fastMembers`, `fastSpecs`, `fastFinish`); the last also sets `lambdaPlaces` and `unitModules` |
| `Compiler/Monomorphize/Solver/Monomorphize.elm` | +933 -205 | more, shorter stages; the fast registry passes; bulk install; end-early check 2 (now with the import graph); `changedOf` |
| `Compiler/Monomorphize/Solver/ReadSet.elm` | +6 -1 | exports `arityHash` |
| `Compiler/Monomorphize/Solver/RegDump.elm` | new, 318 | debug counters of the registry passes; delete |
| `Compiler/Monomorphize/Solver/SpecState.elm` | +1080 -24 | stored name hashes in the state file, bulk load, record lists; `staleRows`: which stored hashes a changed module spoils; format version 8 |
| `Compiler/Pipeline/Partial.elm` | new, 2996 | the skipping itself: facts of a build, rounds, write-back |
| `Compiler/Pipeline/Parts.elm` | new, 591 | the files of the facts |
| `Compiler/Pipeline/StageDump.elm` | +8 -3 | views of some specs only |
| `Compiler/Pipeline/Steps.elm` | +15 -6 | `inlineGiven`: the inliner on a part of the program with given call graph and homes; exports `recordTagged` |

29 files, +7669 -415 lines.
