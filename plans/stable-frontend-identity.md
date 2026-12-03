---
status: partial
updated: 2026-12-03
remaining: "Implement explicit provenance and stable symbols, integrate string lowering, and observe correctness and performance gates."
---

# Stable frontend identity

## Scope

Package 1 of the fast-compile-v2 work preserves dense internal SpecIds while making emitted specialization, lambda, local-tail and string-global symbols independent of unrelated earlier discoveries. Creation identity must survive solver settling, pruning and generated-node insertion. No scheduling, requester duplication, cache policy or representation change belongs here.

The revision-1 backend wire seam is published in the coordination directory as `contract-stable-ids.txt`. It defines versioned, package-qualified unit IDs and explicit owner metadata. The string implementation is committed and integrated into this separate working copy as `0f60f40f`; the frontend implementation is awaiting its focused compilation gate. No full frontend contract emission or acceptance is claimed yet.

## Verified ownership blockers

`Compiler.IR.Mono.SpecializationRegistry` has only `nextId`, `mapping`, `reverseMapping` and `countByGlobal`. There is no immutable creation-key field. Registry settling mutates the reverse mapping, solver finalization and pruning clear the forward mapping, and both solver engines plus CAF hoisting reconstruct the entire record. Therefore adding provenance only inside `Compiler.IR.Mono.Registry` cannot preserve it to code generation. The coordinator must assign the data definition and reconstruction sites before that change.

String globals are not named by Elm code generation. `runtime/src/codegen/Passes/EcoToLLVMTypes.cpp` allocates `__eco_str_N` using `EcoRuntime::stringLiteralCounter` and stores the index per operation in `EcoToLLVMInternal.h`. The lowering pattern reconstructs that same counter name. Frontend-only attributes cannot alter the existing implementation. These backend files need an explicit owner for the stable-name consumer and reference migration.

## Implementation design

Capture the immutable key at creation, before joins. Canonicalize type variables and source/member provenance without process-wide counters. Carry identity independently of the mutable type entry. Build and collision-check a dense-ID-to-external-symbol map once, keeping dense arrays and scheduling unchanged.

Owner-local numbering is appropriate for anonymous lambdas, local tail functions and inliner-generated names. Their counters must be scoped to a stable enclosing specialization, including generated wrappers. Shared specializations require a normalized immutable creation key, not a rank among currently present keys.

Attach version, unit, source-package, source-module and stable-symbol attributes to generated symbols. Preserve or explicitly propagate ownership through backend symbol-producing passes. String storage identity must retain current allocation semantics, with no accidental allocation CSE.

## Required observed gates

Identity tests cover unrelated early insertions, package/sanitization collisions, creation-versus-settled-key differences, repeatability and owner-local helpers. Compile through the shared gate, then observe Stage 4b and Stage 8c fixed points, elm-tests and full E2E. Verify cold/warm parity separately. Measure econaught edits against frozen fast-compile-v2 with five repetitions, including ECO object-cache hit/miss counts and min/median wall times. No result is claimed before its log exists.

## Baseline insertion evidence

The frozen `99ce98d1` compiler built econaught revision `30eb9c47` with a reachable independent init branch inserted. Of 649 original emitted symbols, 90 disappeared and 95 appeared (654 total afterward). The first edited build reused 0 of 2 object partitions. Restoring/replaying exact variants hit the whole-input manifest, so those samples do not establish partial object reuse. Cold and warm text-MLIR and executable SHA-256 hashes matched. Evidence is `bench/identity-before-v1/{result,symbols}.json` in the coordination directory. Timing samples suffered severe shared-machine contention and are not accepted speedup evidence. Probe revision 2 uses distinct edited strings for successive insertions to avoid mistaking manifest reuse for partial object hits.

## Current evidence

A dedicated linked working copy exists at `.worktrees/stable-identity` on `perf/stable-identity`, based on `99ce98d1`. Ownership was expanded on 2026-12-03 to include the explicit provenance schema/transport and string-lowering files identified above. Other packages' exclusive files remain forbidden.

The frontend slice is being implemented in `.worktrees/stable-frontend` (Theo, session `ses_sub_13_1796298571192_2959`); the string-lowering slice is in `.worktrees/stable-strings` (Mira, session `ses_sub_12_1796298478094_5039`). Both have the same frozen base and disjoint source ownership. The canonical wire contract is revision 1 in the coordination directory.

Durable shared-gate jobs are `stable-identity-native-foundation`, `stable-identity-baseline-offline`, and `stable-identity-cache-before-v1`. Logs are in the coordination directory's `logs/`. The first benchmark setup failed fetching an Elm package; the replacement uses a separate copy of the existing verified baseline package cache, not a shared object cache. The dedicated insertion probe adds a reachable econaught init branch with a lambda and new string, then measures edit/restore replays and cold/warm text-MLIR and executable hashes. No correctness or performance success is claimed yet. No integration or push has occurred.
