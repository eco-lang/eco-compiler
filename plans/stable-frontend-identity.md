---
status: partial
updated: 2026-12-03
remaining: "Focused locked Elm gates pending; coordinator must install Backend.withIdentityGraph seam and run full bootstrap/integration gates."
---

# Stable frontend identity

Retain immutable specialization creation keys separately from settled reverse mappings.
Keep dense SpecIds, member/family interning, solver scheduling, and joins unchanged.

External specialization names use versioned canonical provenance and Codec.Sha1.hex.
The Context builds the map once. Unequal keys with equal spellings and duplicate live
identities are distinct hard failures. Types alpha-normalize variables; member sets
sort canonical provenance rather than dense members. Recursive provenance uses
rooted structural ancestor backreferences, not dense IDs or discovery ranks.

Source-lambda provenance is recovered from the final assigned PreMono graph, per
package-qualified definition and local traversal ordinal. This includes Fresh
clones and synthetic lambdas without modifying persisted typed-graph schemas.
Capture qualification retains typed annotations before string rendering. Families
copy typed local-instance paths rather than retaining reused mixed tags. Type
variables share the rooted alpha environment with nested member qualifiers; sets
sort structural member keys then encode in one shared rooted alpha environment.
Equal structural member keys that introduce unresolved variables are rejected
explicitly rather than breaking ties with dense IDs.

Prune and both monomorphizer finish constructors preserve creation provenance.
GlobalOptimize callable CAFs derive from original owner references. Closure-bearing
CafHoist nodes derive from enclosing specialization plus local ordinal. Shared
closure-free hoists use canonical body provenance in the explicit synthetic unit
`eco.unit.v1:` with framed author `eco`, package `hoisted`, module `CafHoist`.
Existing cross-owner hoist deduplication is unchanged. Body keys include call
staging/capture-ABI facts. A shared candidate with a non-spec fast evaluator resolves a retained typed
lambda creation key captured from the pre-hoist graph. Owner metadata is the
compact stable specialization symbol; full canonical keys remain internal for
collision checking.

Whole-graph codegen lambda names derive from enclosing stable specialization and
local traversal ordinal. Local tails derive from stable enclosing function plus
local ordinal. Definitions and helpers receive the frozen revision-1 StringAttr
metadata. No forbidden Backend or C++ files are edited.

Required coordinator seam in GenerateMlir/Backend.elm, immediately after
`Ctx.initContext registry signatures ctorShapes`:

```elm
        |> Ctx.withIdentityGraph monoGraph0
```

Focused tests cover independent early insertion through Pipeline to emitted MLIR,
replay, creation-key retention through joins/updates, alpha normalization, package
identity, deliberate collisions, duplicate definitions, Unicode framing, recursive
provenance, and real synthetic hoist identity after earlier identical insertion.
