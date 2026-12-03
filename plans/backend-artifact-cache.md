---
status: partial
updated: 2026-12-03
remaining: "Driver adoption of purgeBackendManifest's one-shot cold relink on a failed link of a manifest hit, and the typed cache options at every call site (package 3). Stage A unit hit rates under the metadata policy wait for package 1's identity attributes to reach the lowered llvm-dialect symbols; until then the legacy name policy applies."
---

# Backend artifact cache and module-aligned units (Stage A, L5)

Implements Stage A of `design_docs/incremental-builds/11-reuse-mechanics.md`: the L5 object cache
(§2, §6) and module-aligned units with a separate link unit (§5, doc 06 §3, X11). It replaces PR
#32's ad-hoc cache code in `EcoSplit.cpp` (flat `<hash>.o` / `.meta` / `m-*.manifest` files, no
checksums, a manifest of absolute paths, no eviction) and its hardware-sized hash buckets.

## 1. The store (`runtime/src/codegen/EcoArtifactCache.{h,cpp}`)

- **Layout.** `<root>/v3/obj/<k0k1>/<key>.{o,rec}`, `<root>/v3/man/<k0k1>/<key>.rec`,
  `<root>/v3/leases/<pid>-<start>-<nonce>/`. `<root>` is `options.cache.directory`, else
  `ECO_OBJ_CACHE_DIR`, else `~/.cache/eco/obj`.
- **Records.** Magic, layout version, kind, key, object size and XXH3-128, payload, and an
  XXH3-128 over the record. The record is the commit point. A hit needs every field and both
  checksums to verify; anything else is a miss, and a verification failure removes the entry
  (poison = miss, never an unchecked hit, never a failed build). Old layouts and PR #32 files are
  never read: they miss by construction and the pruner removes them after a grace period.
- **Publication** is lock-free: hard link (or copy) to a private name, rename, then the record.
  Concurrent writers of one key race only on atomic renames; any mix is consistent or rejected.
- **Leases.** A hit is hard-linked into the process's lease directory and verified there; the
  caller links that private path, so eviction or poisoning of the shared entry cannot change it.
  An object with a second link is in use and is never evicted. A miss lowers into a scratch file in
  the lease directory and publishes it without a copy.
- **Eviction.** LRU on record mtimes (a hit refreshes them) down to 90 % of
  `options.cache.maxBytes`, at most once per 10 minutes, skipping in-use objects; torn halves,
  dead processes' leases, and old layouts go after a one-hour grace. Only names the store makes are
  ever removed.

## 2. Keys and checks (`EcoSplit.cpp`)

- Unit key: length-prefixed SHA-256 over the layout, producer fingerprint, every job setting a
  worker reads, the semantic `EcoBackendOptions` fields, the LLVM module name (it reaches
  `STT_FILE`), the export lists, and the unit's bytecode (which carries every fact copied onto its
  declarations and import copies). The manifest hash adds the semantic options too.
- Payload: the worker's side reports (`deletedLate`, `markedSurvivors`, gc-leaf report), tagged
  with the unit's module name. B4 and the gc-leaf join run over every unit, reused or lowered; a
  whole-input manifest hit re-runs both from the stored reports before it is accepted.
- `purgeBackendManifest` lets a driver whose link of a hit fails rebuild once cold.

## 3. Units (`runtime/src/codegen/EcoUnitPlan.{h,cpp}`)

- **Metadata policy** (contract-stable-ids.txt revision 1): `eco.unit_id` places a definition;
  `eco.owner` keeps it with its siblings when a unit splits; incomplete or unknown-version
  metadata, or an `eco.symbol_id` naming another symbol, is a hard error.
- **Legacy policy** for producers without metadata: the source module read from the symbol name,
  under separate unit ids, so legacy objects never hit under the metadata policy.
- **Followers** (helpers without a unit) join the unit and owner of all their referrers when those
  agree; entry points, shared helpers and unresolvable cycles go to the link unit
  `eco.unit.v1:link`, which also holds every non-symbol top-level operation. Resolution reads only
  the previous round's state, so module order cannot change it.
- **Splitting.** A unit over 8192 function ops splits into `ceil(ops/4096)` sub-units by a jump
  consistent hash of the owner key; the count depends only on that unit's size.
- **Workers.** Units are many, workers are `mlirSplitPartitionCount`'s count; a pool lowers units
  largest first. Membership is independent of the worker count and of the cache.
- `options.splitLpt` keeps the old fixed-count LPT partitioning for experiments.

## 4. Tests

- `test/codegen/EcoArtifactCacheTest.cpp` (target `run-artifact-cache-test`): exhaustive record
  poisoning, poisoned/torn objects, foreign and old-version records, old-layout cleanup sparing
  user files, manifests with bad members, LRU with in-use leases, dead-lease cleanup, twelve racing
  stores, RapidCheck corruption and codec properties.
- `test/codegen/EcoUnitPlanTest.cpp` (target `run-unit-plan-test`): legacy names, followers, link
  unit, split by owner, RapidCheck order independence and edit locality.
- `test/scripts/obj-cache-e2e.js`: on a real application, warm == cold executable (manifest and
  per-unit hits), cache off and every worker count give the same units and bytes, reused side
  reports equal fresh ones, poisoned caches give the cold executable, per-edit hit/miss/dirty-unit
  report with warm == cold, and four concurrent builds with entries deleted under them.
