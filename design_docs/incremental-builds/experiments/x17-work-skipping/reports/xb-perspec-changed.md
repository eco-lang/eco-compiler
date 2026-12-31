# Files changed relative to `inv/wa-merge/p/src` (pre-rebase source)

| File | Purpose |
|---|---|
| `Compiler/Pipeline/PerSpec.elm` (new) | S2: the late passes decided per spec and per pass; its store and write-back |
| `Compiler/Pipeline/SpecStore.elm` (new) | the stored facts of every spec (hash of what the inliner sees, of what callers see, shallow entry, slice, read set), one file, an entry decoded on demand; change files |
| `Compiler/Pipeline/Partial.elm` | exposes everything; `store` returns what it made; `skip` takes what to do after the choices as an argument (`skipVia`); `unitsByTypes` also gives the names of the types; `settleAgain` takes the own specs as a predicate, and returns early for S2 when its inputs did not change; carries over wa-merge's late `laterNow` fix |
| `Compiler/MonoOpt/InlineSimplify.elm` | `optimizeSome`: rewrite only some specs; specs without a body are never copied |
| `Compiler/Pipeline/Steps.elm` | `inlineSome`, the same through the step |
| `Compiler/Pipeline/StageDump.elm` | `viewRows`: the `seen` rows as data, with "can be copied" |
| `Compiler/GenerateMlir/Slices.elm` | a memo can be given stored shallow entries; `keyFrom` (unit key from slices); the per-spec slices are returned; `bytes` |
| `Compiler/GenerateMlir/Backend.elm` | `Skip.keys`: unit keys that are known already are not computed again |
| `Builder/Generate.elm` | bit 256 of `test.pm` picks S2; the full build stores also S2's facts |

Size (`diff` against `inv/wa-merge/src-m`, lines added / removed): PerSpec 2,969 new; SpecStore 303 new; Partial 119/44;
InlineSimplify 28/8; Slices 31/15; StageDump 11/4; Steps 10/5; Backend 8/1; Generate 4/3. No other file differs.
