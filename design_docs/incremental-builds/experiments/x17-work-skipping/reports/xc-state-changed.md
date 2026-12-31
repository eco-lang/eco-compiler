# Files of `xc-state/p/src` that differ from `xa-rebase/p/src`

| File | Lines | What for |
|---|---|---|
| `Builder/Generate.elm` | +11 -7 | passes `Contribution.Given`; loads all nodes (`Partial.whole`) before facts are stored and before the full back half after a give-up |
| `Compiler/IR/Mono.elm` | +20 -2 | `notLoaded`, `isNotLoaded`: the sentinel node |
| `Compiler/Monomorphize/Contribution.elm` | +28 -2 | types `Given`, `Unread`; `Probe` (measurement only, delete) |
| `Compiler/Monomorphize/DynamicTypes.elm` | +1 -1 | exports `setPrintTypes` |
| `Compiler/Monomorphize/LambdaFacts.elm` | +2 -2 | exports `isComplete` |
| `Compiler/Monomorphize/Solver/Monomorphize.elm` | +99 -15 | bit 256: by-need bulk install, references of unloaded nodes from the records, node loading in the fast registry passes, the accessors handed to `Partial`; bit 512: the probe |
| `Compiler/Monomorphize/Solver/SpecCodec.elm` | +90 -2 | four new fields of a record: `completed`, `look`, `held`, `params` |
| `Compiler/Monomorphize/Solver/SpecState.elm` | +423 -51 | format version 9; `bulkInstall` with by-need; `Unread`, `fetch`, `refsOf`, `heldOf`, `aliasOf`; `probeNeed` and `IndexOnly` (measurement only, delete); length in front of the string and row parts (used only by the probe so far) |
| `Compiler/MonoOpt/LambdaHome.elm` | +210 -1 | `planByNeed`: lambda homes from the `held` summaries |
| `Compiler/Pipeline/Partial.elm` | +212 -30 | loads the nodes it works on (`need`, `whole`, `loadedOnly`), the `nodesLoaded` counter, `aliased` by record, `runProbe` (delete) |
| `Compiler/Pipeline/Steps.elm` | +1 -1 | `noDumps` has `unread = Nothing` |

11 files, +1097 -114 lines. `p/src/README` is new.
