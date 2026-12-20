---
status: partial
updated: 2026-12-19
remaining: "Built, with the tests the user's trimmed list (U7) allows, all green; see 'As built'. Held, on the user's go: the whole test binary and stress-test, full, check, bootstrap, the forced-leg matrix of the index (sync/drain x suites, run once at step 10), the signal storm leg, the static musl Docker check, Mac and Windows builds."
---

# `eco run` tiering 07: tier-1 objects in the unit cache

Part of the series indexed in `plans/eco-run-tiering.md` (the index; its Part 3 is the contract
and wins over this plan on any name, constant or rule). Design source: plan 14 Appendix A.10.
"Verified" means read in the code on 2026-12-18, before steps 02-06 landed; anything that depends
on code those steps create is named by the index's contract and marked **UNVERIFIED (lands in
NN)** where its exact shape matters. The implementer re-reads every such site as landed before
step 1 (step 0 below).

## Goal

After this step, a tier-up (06's tier job) uses the eco-run object cache of plan 13 exactly as a
tier-0 lowering does, with a kind of its own:

- **Lookup** in the tier job's lowering stage (06's `lowerHot`, on a tier thread, or on thread 0
  inside a demand pause under the test build's sync mode), after stage 1 has built the tier-1 unit
  module and before stage 2 lowers it: never before `main`, never for a unit that is not hot (a
  lookup exists only inside a tier job, and tier jobs exist only for units in `TierState::Queued`).
- **Hit:** the stored object and facts pass the pre-link check, which for a hot entry includes
  02's `eco::hotObjectRefusal` on **every** hit, and then go to `publishHot` with no backend work
  (index 3.2: "A cache hit goes `Queued -> Lowering -> Linking` with no backend work").
- **Store:** a missed tier-1 object is queued for the cache's writer only after `publishHot`
  returned success, i.e. after its slots were redirected (JITC_003's rule, extended). Under review
  ruling R-A the link is compile thread 0's (06's `publishHotUnit`), so the store copy and the
  held cache entry travel with the lowered object in `tierLowered_` and thread 0 calls
  `cache->linked` after `publishHot`. An abandoned or cancelled tier-up stores nothing.
- **Key:** kind `CachedKind::HotUnit = 3`; the content digest of **the tier-1 unit module** (cloned
  with the split facts of `kTierUpLevel`, D13 (a)); every field of the tier-1 `UnitRequest`
  (`lowering.optLevel = kTierUpLevel`, `bodyPrefix = kHotBodyPrefix`, `moduleName =
  eco-hot-<head>`), through 13's unchanged key machinery.
- **Pre-link check** compares the facts' bodies with `request.bodyPrefix + member`, so a tier-0
  entry can never pass for a tier-1 one or the reverse, and for `HotUnit` runs
  `eco::hotObjectRefusal(object, bodies)` (no initialiser, no data, no global symbol but the
  bodies; index 3.1, R8), because a hit never passes `lowerUnitModule`, where 02 runs that check.
- **Report:** the cache report's `kind` column says `hot`, its `why` column `tier`; the unit log's
  `tier` rows (06) carry `hit` or `miss` in their `cache` column; `--verbose` counts tier hits.

Tier-0 entries, tier-0 keys, tier-0 objects and AOT objects stay byte-identical. Tiering stays off
by default (`kDefaultTierPolicy = TierPolicy::Off`, owned by 05; step 10 keeps it and makes only
`--optimize` tier, D4 as ruled).

**Non-goals.** Any change to *when* units tier (hotness is in-run only, index Part 1 non-goals: a
cached tier-1 object is used only once its unit is hot **in this run**; for this step: since U15,
`plans/jit-runtime-opt-02-cached-profiles.md` adds profile-predicted tier-ups and lookups); preloading or seeding
tier-1 entries before `main`; a separate cache directory or cap for tier-1 entries; caching the
tier split facts; any change to 13's file format beyond accepting kind 3.

## Depends on / provides

### Uses

| from | name (index Part 3) | used for |
|---|---|---|
| 02 | `UnitRequest::bodyPrefix` (keyed by `appendUnitRequestKey`), `eco::kLazyBodyPrefix`, `eco::kHotBodyPrefix`, `hotUnitRequestFor(plan, u, lowering)`, `LoweredUnit::abiStable`, `LoweredUnit::abiChanged`, `kTierUpLevel`, `eco::hotObjectRefusal(llvm::MemoryBufferRef, llvm::ArrayRef<std::string>)`; the tier-1 module from `buildUnitModuleFor` with the tier split facts | the request and module a tier key is computed from; the pre-link prefix; the hot-object check on every hit; `abiStable` on a hit |
| 03 | `LazyEngine::publishHot(uint32_t unit, LoweredUnit lowered) -> llvm::Error` (under D2 (a') also the defaulted `placement` and `hold`; an error means "abandon", never `LinkLeftNoTrace`); `kTierSlabReserve` and its refusal | the link of a hit or a miss; which failures implicate a cached entry |
| 05 | `ECO_RUN_TIER`, `ECO_RUN_TIER_HOT_MS` classified run-only in `EcoRunCacheEnv.def` | unchanged key; checked by `check-run-cache-env` |
| 06 | `LowerReason::TierUp` (`EcoJITTypes.h`), `currentLoweringReason()` inside tier jobs, `TierState`, the engine's tier job (stage 1 with the tier split facts, stage 2 with `__eco_hot.` bodies, `CacheUse::None`, then `publishHot`), the unit log `tier` row with its `cache` column, `LazyTotals::{tierPublished, tierAbandoned}`, `LoadOptions::{tier, tierHotNs}`, the plain option fields `LoadOptions::{tierSelect, tierDrainLimit, tierSync}` (what engine-level tests set; the engine reads no `ECO_RUN_TIER_TEST_*` variable, index 3.1), the split of the tier job under R-A (`lowerHot` on a tier thread, `publishHotUnit` on compile thread 0, the lowered object held in `tierLowered_`), the test build `ECO_RUN_TIER_TESTING` (`eco-run-tiertest`, `ECO_RUN_TIER_TEST_SELECT`, `ECO_RUN_TIER_TEST_SYNC`, `ECO_RUN_TIER_TEST_DRAIN`, read only by the test hosts) | the hook points; tests |
| 13 (landed) | `UnitObjectCache`, `CachedKind`, `UnitCacheKey`, `HeldCacheEntry`, `cacheLookup`, `preLinkCheck`, `storeCopies`, `implicatedHits`, `Cache::{key, lookup, linked, loadFailed}`, the last-run record, `encodeUnitFacts` / `decodeUnitFacts` | everything below |

The tier job's two halves are 06's: `LazyEngine::lowerHot` (stages 1-2, on a tier thread, or on
thread 0 in sync mode) and `LazyEngine::publishHotUnit` (the link, compile thread 0 only; index
3.1, R-A). "The tier producer" below means `lowerHot`. This plan widens 06's per-unit
`tierLowered_` slot from `std::optional<LoweredUnit>` to a record `{lowered, cacheKey, entry
(HeldCacheEntry), copy (store copy), cache (CacheUse: hit, miss or none)}` (index 3.1, engine tier
flag row): the hit flag, the key, the held entry and the copy are what `publishHotUnit` needs for
`loadFailed` / `cache->linked`, and the `cache` value fills the `tier` row's `cache` column (index
3.5), which thread 0 writes after `publishHot`.

### Provides

| thing | name and place |
|---|---|
| cache kind | `CachedKind::HotUnit = 3` (`runtime/src/jit/EcoUnitCache.h`) |
| kind spelling | `hot` in the report's `kind` column, in the last-run record and in `entryKey`'s `kind=` line (`EcoRunCache.cpp`) |
| reason spelling | `tier` for `LowerReason::TierUp` in the report's `why` column (`whyName`, `EcoRunCache.cpp`) |
| counter | `cache::Counters::tierHits` (`EcoRunCache.h`); the `--verbose` line `eco-run: cache: <n> hits (<s> speculative, <t> tier), ...` |
| engine | `LazyEngine::cacheLookup` takes the entry's `CachedKind` and a `recordStats` flag; the tier producer uses `CacheUse::Lookup` when a cache is open; the tier job's store after `publishHot` |
| tests | `test/jit/JitTierCacheTest.cpp` (`JitTierCache/*` in the test binary); new cases in `test/jit/EcoRunCacheTest.cpp`; `tier-store-after-publish` and `tier-warm` in `test/eco-run/run_cache_test.py`; `test/eco-run/src/TierCacheRun.elm` |
| invariants | JITC_001 and JITC_003 amended (JITC_004 stays unused) |

Later steps (08, 09, 10) need nothing from this one except that tier-1 entries exist; 09 measures
warm tiered runs with it, 10 documents it.

## Current state (verified 2026-12-18)

1. **Kinds.** `enum class CachedKind : uint32_t { CodeUnit = 1, DataUnit = 2 }`
   (`EcoUnitCache.h:44`). `kindName` maps everything but `DataUnit` to `"code"`
   (`EcoRunCache.cpp:99`), so a third kind would silently be reported and keyed as `code`.
   `decodeHeader` rejects any kind other than 1 and 2 (`EcoRunCache.cpp:356-357`); `lookup`
   rejects a header whose kind differs from the key's (`EcoRunCache.cpp:1503-1504`).
2. **Key.** `entryKey` hashes `eco-run-cache-entry=1`, the engine digest, `kind=<kindName>`,
   `content=<hex>` and the request lines (`EcoRunCache.cpp:309-316`). `Cache::key` fills
   `UnitCacheKey{digest, kind, head, why}` (`EcoRunCache.cpp:1423-1438`). The request lines come
   from `appendUnitRequestKey` (`EcoUnitLoweringKey.cpp:136-150`: `moduleName`, `owned`, every
   `lowering.` field); `kUnitRequestFields = 3` with a `static_assert`
   (`EcoUnitLoweringKey.cpp:29, 45-46`), so 02's `bodyPrefix` forces its classification there.
3. **Reason.** `whyName` has `start`, `eager`, `demand`, `speculative` and no `default`
   (`EcoRunCache.cpp:101-109`); a fifth enumerator returns `"-"`. `lookup` counts
   `speculativeHits` when `why == Speculative` (`EcoRunCache.cpp:1533-1534`); `Counters` has
   `hits, speculativeHits, misses, ...` (`EcoRunCache.h:191-195`); the driver's `--verbose` line
   prints `<hits> hits (<speculativeHits> speculative), ...` (`EcoRunDriver.cpp:379-383`). No test
   matches that line (grep of `test/`, 2026-12-18).
4. **Engine lookup.** `LazyEngine::cacheLookup` digests the module (`unitContentDigest`), appends
   the request lines and picks the kind from `isData` only (`EcoLazyEngine.cpp:481-493`); it
   records `"  cache digest"`, `"  cache lookup"`, `"  cache check"` and `"JIT link + load"` into
   `options_.stats` (`EcoLazyEngine.cpp:515-523`). `produce` stores the unit log's cache column in
   `requests_[unit].cache` (`EcoLazyEngine.cpp:562`; one slot per unit, `EcoLazyEngine.h:350-357`),
   which the tier-0 rows read (`EcoLazyEngine.cpp:944, 1062`).
5. **Pre-link check.** `preLinkCheck` requires `l.bodies[k] == "__eco_body." + request.owned[k]`
   (`EcoLazyEngine.cpp:445-451`; 02 moves the literal to `kLazyBodyPrefix`) and that the object
   defines every body. On failure `cacheLookup` calls `loadFailed` and reports a miss, so the
   caller lowers afresh (`EcoLazyEngine.cpp:503-508`).
6. **Store.** `publishHeld` takes the store copies before the link consumes the object
   (`storeCopies`, `EcoLazyEngine.cpp:633-650`), links, and only after success calls
   `cache->linked(key, currentLoweringReason(), copy)` (`EcoLazyEngine.cpp:748-751`). On a link
   failure with a hit it deletes the implicated entries (`implicatedHits`: none when the error
   contains `CodeSlab::kExhaustedPrefix`, `EcoLazyEngine.cpp:670-686`) and relinks afresh only after
   `LinkLeftNoTrace` (`EcoLazyEngine.cpp:703-745`). `Cache::linked` reports `linked`, queues a
   `Linked` record job, and queues the store unless the keyed environment changed, the entry is
   above cap/4 or the queue is full (`EcoRunCache.cpp:1542-1589`).
7. **Facts.** `encodeUnitFacts` / `decodeUnitFacts`, header `eco-unit-facts=2`, six sections
   `bodies, stamped-defs, all-defs, leaf-decls, external-names, diagnostics`
   (`EcoUnitDigest.cpp:89-95, 130-191`). `decodeUnitFacts` fills only those fields; it would leave
   02's `abiStable` at its default.
8. **Last-run record.** `Job::Linked` appends `"<kindName> <key hex> <head>"`
   (`EcoRunCache.cpp:923-926`); `readRecord` refuses the **whole record** if any line's kind is
   not `code` or `data` (`EcoRunCache.cpp:1249`). `lastRunHeads` filters by kind
   (`EcoRunCache.cpp:1615-1640`) and is called by no product code (only `EcoRunCacheTest.cpp` and a
   fake in `JitObjectEventsTest.cpp:537`). Prefetch walks every record line
   (`EcoRunCache.cpp:1291-1325`).
9. **Bypass.** `ECO_CALL_CENSUS` is of the bypass class (`EcoRunCacheEnv.def:55`): the cache is off
   whenever the census (and its `.init_array` objects, index Part 1) is on.
10. **E2E cold/warm.** `run_cache_test.py` retired every case that needs a run to have stored
    something: stores are written by a detached writer and dropped at exit (JITC_003), so how much
    a short run stores depends on host load (`run_cache_test.py:16-21`). Engine-level cache tests use
    a synchronous fake `UnitObjectCache` (`JitObjectEventsTest.cpp:481-538`, `cachedRun`).
11. **Rows.** JITC_001, JITC_002, JITC_003 have six fields each (`invariants.csv:969-971`).

## Design

### 1. Where the cache sits in the tier job

06's tier job is, per unit: stage 1 (clone the unit with the tier split facts into the tier-1 unit
module), stage 2 (`lowerUnitModule` with `hotUnitRequestFor`), the checks (`abiStable`, no init
section), then `publishHot`. This step changes it to:

```
lowerHot (unit u, after admission; LowerReason::TierUp; no scheduler lock held;
          a tier thread, or thread 0 inside a demand pause under the test build's sync mode)
  m   = tier-1 unit module of u                       // stage 1, unchanged (06)
  req = hotUnitRequestFor(plan, u, lowering)          // 02
  if cache open and main started:
      entry.key = key(HotUnit, head(u), TierUp, digest(m), lines(req))     // never recorded in stats
      hit = lookup(entry.key) && decode facts
            && preLinkCheck(prefix = req.bodyPrefix)  // bodies are req.bodyPrefix + member, defined
            && hotObjectRefusal(object, bodies) == "" // every HotUnit hit (index R8)
      if decode, pre-link check or hot-object check failed:
          loadFailed(key, reason); hit = false        // then a fresh lowering in this job
  if hit:   lowered = cached object + facts; lowered.abiStable = true; lowered.abiChanged = {}
            lowered.diagnostics = ""                  // tier warnings are never printed (3.4)
  else:     lowered = lowerUnitModule(m, req, cancel) // stage 2, unchanged (06; it runs
                                                      // hotObjectRefusal itself)
  06's checks (abiStable)
  copy = hit ? none : copy of object + encodeUnitFacts(lowered)     // before publishHot consumes it
  use = !looked ? None : hit ? Hit : Miss                 // looked: the lookup above ran
  tierLowered_[u] = {lowered, entry.key, entry, copy, use}   // 06's slot widened (index 3.1)

publishHotUnit (unit u; compile thread 0 only, R-A)
  hit = tierLowered_[u].cache == Hit; key = tierLowered_[u].cacheKey
  err = publishHot(u, tierLowered_[u].lowered)
  if err:  if hit and the error implicates the entry: loadFailed(key, oneLine(err))
           -> Abandoned (06's failure path; no second attempt)
  else if tierLowered_[u].cache != None:
           cache->linked(key, TierUp, copy)           // JITC_003: only after the redirect
```

The pair keeps 06's split (review ruling R-A: tier threads only lower; thread 0 links and
publishes). `currentLoweringReason()` is `TierUp` on both threads (06 sets it in `publishHotUnit`
too), so the `linked` report says `tier`. A unit cancelled or abandoned between the two halves
drops its `tierLowered_` slot, and with it the copy: nothing is stored.

Reasons:

- **Lookup after stage 1, not before admission.** The key covers the tier-1 module's digest (13
  Design 2: "the module digested is the module lowered"), and that module exists only after stage
  1, which needs the tier split facts (D13 (a)). So a hit still pays the one-time tier facts build
  and stage 1; it saves stage 2 (the backend), as a tier-0 hit does. The state machine is
  unchanged (index 3.2: a hit passes `Lowering` with no backend work).
- **Rejected: keying a tier-1 entry by the tier-0 module's digest plus the level** (which would let
  a hit skip the tier facts). The tier-1 module holds import copies of *other* units' functions,
  chosen by whole-program facts built at `kTierUpLevel` (`EcoSplit.cpp:945-952`, index Part 1); the
  tier-0 module of the same unit does not contain them, so an edit to another unit's leaf would
  leave such a key unchanged and reuse a stale inlined copy. Unsound.
- **Never before main** holds by construction (tier jobs start after `markMainStarted`, index 3.3
  rules 2 and 10, and `ECO_RUN_TIER_HOT_MS=0` queues pre-main units at `markMainStarted`; in the
  test build's sync mode the pre-main units are tiered inside `markMainStarted`, after the
  scheduler's main-started flag is set, so their lookups happen, index 3.6). The
  tier producer also checks the engine's main-started flag before it looks up and passes
  `CacheUse::None` otherwise: a guard that costs nothing and turns a future scheduling bug into a
  miss instead of a pre-main hit. The engine test (`JitTierCache/lookupsOnlyAfterHot`) pins it.

### 2. The kind and its spelling

- `CachedKind::HotUnit = 3`. `kindName` becomes a `switch` with no `default` (`code`, `data`,
  `hot`), so a fourth kind cannot be misreported. `decodeHeader` accepts 1, 2, 3. The layout version
  stays 1: an older eco-run never reads this binary's tree (`v1/<build id>/`, per binary), and the
  file format is unchanged.
- `entryKey`'s `kind=` line says `hot`. Code and data keys are unchanged (their `kind=` text is
  the same), so every tier-0 entry stays valid; a test pins two golden keys.
- `whyName(TierUp)` = `tier`: 06.1 added the case (R9); this step checks its spelling and changes
  it only if it is not `tier`.
- The last-run record gets `hot <key> <head>` lines; `readRecord` accepts `hot`. Prefetch then
  warms tier-1 entries too (they are read seconds after start, so prefetch helps when the page
  cache is cold). An older eco-run that reads a record with `hot` lines refuses the record, which
  costs it only that run's "settings changed" line: its entries live under another build ID, so
  its prefetch would find none of them anyway. Rejected: leaving tier-1 entries out of the record
  (no compatibility gained that matters, and prefetch lost).
- `Counters::tierHits` counts hits whose key's `why` is `TierUp`; `--verbose` prints
  `eco-run: cache: <n> hits (<s> speculative, <t> tier), <m> misses, ...`. Hits stay one total.

### 3. The key of a tier-1 entry

Exactly index 3.6. Nothing new is keyed by this step: the kind (`hot`), the tier-1 module's digest
and the request lines (02's `bodyPrefix` line, `moduleName=eco-hot-<head>`,
`lowering.optLevel=<kTierUpLevel>`) all reach `entryKey` through 13's code. Tiering settings
(`--tier`, `ECO_RUN_TIER`, `ECO_RUN_TIER_HOT_MS`, `kTierHotCpu`, k) are run-only and unkeyed:
they change *which* units tier and *when*, never a tier-1 object. The test-build variables
(`ECO_RUN_TIER_TEST_*`) are `ECO_RUN_*` and so run-only by M23.

**The engine key also holds the run's base level** (verified 2026-12-18): `openUnitCache` appends
the base `ObjectLoweringOptions` lines of the run's `LoadOptions` (`optLevel`, `unitMaxOps`, ...)
to the engine key (`EcoRunDriver.cpp:688-693, 715`; `EcoRunCache.cpp:296`, `t += in.loweringLines`),
and every entry key starts from the engine digest. So a tier-1 entry's key depends on the base
level too, not only on `lowering.optLevel = kTierUpLevel`: identical tier-1 objects made by runs
with different base levels are stored once per base level. Accepted (it costs disk, never
soundness; un-keying the base level for hot entries would need a second engine digest). From step
10 on, `--tier` / `ECO_RUN_TIER` choose the base level of an `--optimize` run (`-O0` tiered, `-O2`
off), so toggling them switches between two key sets: they are still not keyed themselves, the
base level they select is. JITC_001's text says so (below).

**Under D13 (b)** (if the user overrules the recommendation) the tier-1 module would equal the
tier-0 module, so its digest equals tier 0's; the kind and the request lines (level, prefix, module
name) still keep the keys apart. Nothing in this step changes; JITC_001's text says "the split
facts the tier-up used" rather than naming a level.

**Phase 6.5 (counting detector; `plans/eco-run-tiering-06x5-counting-detector.md`) lands before
this step.** If its code is in the tree, re-read `EcoUnitLoweringKey.cpp` and `LazyEngine::request`
as it left them: a tier-0 request may carry the keyed `counting` line, a `HotUnit` request never
does, and the engine key is unchanged, so tier-1 entries are shared between detector settings
(one engine test warms under one detector and runs under the other; JITC_001 names the line).

### 4. The hit path and `abiStable`

A hit's `LoweredUnit` comes from `decodeUnitFacts`, which does not carry `abiStable` /
`abiChanged`. Only objects whose lowering reported `abiStable` reach `publishHot` (06's check), and
only those are stored (Design 1), so every tier-1 entry was ABI-stable when it was made; the key
fixes the module and every lowering input, so the same lowering would be stable again. The tier
producer therefore sets `abiStable = true`, `abiChanged = {}` on a hit.

Rejected: adding an `abi-stable` section to the facts (`eco-unit-facts=3`). It would invalidate
every tier-0 entry once for a fact that the store rule already implies. **Under D6 (b)** (per-member
ABI hashes compared across levels) the facts must carry the hashes: then 02 bumps the facts
version (index D6 (b) row) and this step stores and decodes them instead of setting the flag.

The hit's `diagnostics` are cleared, never printed (index 3.4: warnings of a tier job are never
printed). They stay in the stored facts of a miss so the facts format is the one tier 0 uses.

### 5. Failures

| failure | what happens | why |
|---|---|---|
| lookup miss, I/O error, rejected entry | lowered afresh (13's rules unchanged) | 13 |
| facts do not decode, or pre-link check fails (bodies not `__eco_hot.<member>`, object lacks a body, `hotObjectRefusal` names an initialiser, data or another global symbol) | `loadFailed(key, reason)` deletes the entry, then the same tier job lowers afresh and goes on | as tier 0 (`EcoLazyEngine.cpp:503-508`); no link happened, so nothing is left behind |
| `publishHot` fails with a hit | `loadFailed` for the entry unless the error is the slab (`CodeSlab::kExhaustedPrefix`) or the tier slab reserve; the unit goes `Abandoned` (no relink in this run) | `publishHot`'s error never says whether the link left symbols defined (index 3.1: "never reported as `LinkLeftNoTrace`"), so a second link of the same `__eco_hot.` names is not known to be safe. The next run lowers it afresh |
| `publishHot` fails with a fresh object | nothing stored, `Abandoned` (06) | 06 |
| cancelled (`finishForExit`) between lookup and link | nothing stored | the job yields no object |
| cancelled during the link | the link finishes (index 3.3 rule 8); if it succeeds the store is queued, and the writer drops it at exit (JITC_003) | unchanged |

The slab-reserve refusal must be recognisable. This step adds `inline constexpr const char
*kTierSlabReserveRefusal` to `EcoTiering.h` (owner 07, index 3.1), makes 03's reserve refusal in
`publishHot` start with it, and teaches `implicatedHits` (or the tier path's own check) to skip it
and `CodeSlab::kExhaustedPrefix`. (Index rule: a later step may change code an earlier step
created.)

### 6. What the tier job records

- `cacheLookup` gains `bool recordStats`; the tier producer passes `false`, so no tier lookup adds
  to `"  cache digest"`, `"  cache lookup"`, `"  cache check"` or `"JIT link + load"` (index 3.1:
  tier jobs record nothing into the shared phases; their time goes to 06's `tier-up units` row,
  which already spans the whole job).
- The tier producer does **not** write `requests_[unit].cache` (tier 0's column for that unit). It
  hands its own `0 none | 1 hit | 2 miss` to 06's `tier` row writer (06's row has a `<cache>`
  column, index 3.5; 06 writes `none`). How it is passed depends on 06's row writer, **UNVERIFIED
  (lands in 06)**: a field of the tier job's result, or a per-unit `tierCache` atomic beside
  `Request::cache`.
- The cache's own report: `hit` / `miss` / `load-failed` lines with kind `hot` and why `tier`;
  `linked` lines with why `tier` and reason `hit` or `miss`; `store` lines with kind `hot`.

### 7. Speculation and tier-0 interplay

Unchanged: speculative jobs and demand lowerings look up and store tier-0 entries (kind `code`) as
today; a tier-1 entry is never offered to them (another kind, another key). A unit can have both
entries; both are kept and evicted by 13's LRU like any other.

## Implementation steps

Each step names its check. Tests are written first and seen failing (red) before the code makes
them pass. Scratch and logs under `/tmp/ecorun/tier/07/`. Builds: `cmake --build build --target
<t>`; test programs with `--optimize` (plus `--debug` where they use `Debug.*`).

**Step 0. Re-read the landed code.** Read 02-06 as landed: `UnitRequest::bodyPrefix` and how 02
keyed it (conditional line or key-version bump); `hotUnitRequestFor`; `LoweredUnit::abiStable`'s
default; `publishHot` and the slab-reserve refusal text (03, 06); `lowerHot`, its `CacheUse::None`,
`publishHotUnit`, `tierLowered_`'s type, the tier row writer (thread 0) and its cache column (06);
`LowerReason::TierUp` and its `whyName` case `tier` (06.1, R9); the plain option fields
`tierSelect`, `tierSync`, `tierDrainLimit` that the engine tests set (the engine reads no
`ECO_RUN_TIER_TEST_*` variable; only the test hosts are built with `ECO_RUN_TIER_TESTING`, 06). Record each name that differs from this plan in a "Notes" section of
this file; the roles stay. Check: the notes list exists, or says "no differences".

**Step 1. Cache library tests (red).** In `test/jit/EcoRunCacheTest.cpp` add the cases of "Tests /
Unit, cache library". Build `eco-run-cache-test`; run `run-eco-run-cache-test` once into
`/tmp/ecorun/tier/07/cache-unit-red.txt`. Check: the new cases fail (kind 3 refused, `kind=code`
for HotUnit, no `tier` why, record refused); the old ones pass.

**Step 2. The kind in the library.**
- `EcoUnitCache.h`: `enum class CachedKind : uint32_t { CodeUnit = 1, DataUnit = 2, HotUnit = 3 };`
  and its comment ("the object of one code unit, of the tier-1 re-lowering of one code unit
  (`plans/eco-run-tiering.md`), or of the data unit").
- `EcoRunCache.cpp`: `kindName` as a `switch` (`code`, `data`, `hot`); `whyName`'s
  `case LowerReason::TierUp: return "tier";` is 06.1's (R9): check it, never add a second case; `decodeHeader` accepts 3; `readRecord` accepts
  `hot` and maps it to `HotUnit`; `lookup` counts `tierHits` when `key.why == LowerReason::TierUp`;
  `counters()` copies it.
- `EcoRunCache.h`: `Counters::tierHits`; the file comment's kind list.
- `test/jit/eco-run-cache-tool.cpp`: nothing (it prints the kind number); check `info` on a kind-3
  entry prints `kind 3`.
Check: `run-eco-run-cache-test` green (one run, into `cache-unit.txt`); `eco-run-cache-tool` builds.

**Step 3. Engine tests (red).** Create `test/jit/JitTierCacheTest.cpp` (cases under "Tests /
Engine"), register `registerJitTierCacheTests` in `test/jit/JitTests.hpp` and the test binary's
`main`, add the file to `test/CMakeLists.txt` beside `jit/JitObjectEventsTest.cpp`. It uses its own
synchronous file-backed fake `UnitObjectCache` (the pattern of `JitObjectEventsTest.cpp:481-538`,
extended to record `(kind, head, why)` per `key`, `lookup`, `linked` and `loadFailed` call, and with
hooks to substitute or edit a stored entry). Build `test`; run `build/test/test --filter
JitTierCache` once into `/tmp/ecorun/tier/07/engine-red.txt`. Check: every case fails (no tier
lookups happen: 06 passes `CacheUse::None`).

**Step 4. The engine.**
- `EcoLazyEngine.{h,cpp}`: `cacheLookup(uint32_t unit, CachedKind kind, mlir::ModuleOp module,
  const UnitRequest &request, bool lookup, bool recordStats, HeldCacheEntry &entry, LoweredUnit
  &out)`; the two existing callers pass `isData ? DataUnit : CodeUnit` and `recordStats = true`
  (behaviour unchanged). Head for `HotUnit`: `headName(unit)`.
- `preLinkCheck`: the body comparison uses `request.bodyPrefix + request.owned[k]` (02 left
  `kLazyBodyPrefix` there); its message names the expected prefix. When the kind is `HotUnit` it
  then returns `eco::hotObjectRefusal(l.object->getMemBufferRef(), l.bodies)` as an error when not
  empty, so every hot hit is checked as a fresh hot lowering is.
- The tier producer (06's `lowerHot`): when `options_.unitCache` is set and main has started,
  compute the key with `CachedKind::HotUnit` and `LowerReason::TierUp` (from
  `currentLoweringReason()`), look up, and on a hit build the `LoweredUnit` as Design 4 says; take
  the store copy with `storeCopies` (one entry) for a miss; put the `HeldCacheEntry` and the copy
  into `tierLowered_[u]` beside the object; never write `requests_[unit].cache`.
- The tier publish step (06's `publishHotUnit`, compile thread 0, R-A): `publishHot`; on success
  `cache->linked(entry.key, LowerReason::TierUp, std::move(copy))`; on failure with a hit,
  `loadFailed` unless the error is the slab or the tier reserve (Design 5), then 06's abandonment
  path. Under the test build's sync mode both halves run on thread 0 inside one demand pause;
  nothing here differs.
- The tier row's `cache` column from the job's own value (Design 6).
- `EcoRunDriver.cpp:379-383`: the `--verbose` cache line with `(<s> speculative, <t> tier)`.
Check: `build/test/test --filter JitTierCache` green (once, `engine.txt`); `--filter JitObjectEvents`
and `--filter JitSpec` green (unchanged tier-0 cache paths).

**Step 5. E2E (red, then green).** Add `test/eco-run/src/TierCacheRun.elm` (Tests / E2E), compiled
by `run-eco-run-tests.sh`'s `compile` loop (`run-eco-run-tests.sh:115`); add the two cases to
`run_cache_test.py` and an optional `--tier-eco-run <eco-run-tiertest>` argument, passed by the
script when the test-build binary exists (`run-eco-run-tests` gains a `DEPENDS eco-run-tiertest`
in `CMakeLists.txt:1985` if 06 did not add it). Run them red against a build of step 4 with the
tier lookup disabled by a local edit (never committed), then green. Check: both cases pass once in
the `run-eco-run-tests` log.

**Step 6. Invariants and docs** (texts below). Check: `awk -F';'` shows six fields for the rows
JITC_001 and JITC_003 of `design_docs/invariants.csv`; `docs/eco-run.md` builds into the help-text check (`help-env` case, unchanged).

**Step 7. Gates** (below), each once, output under `/tmp/ecorun/tier/07/`.

## Tests

### Unit, cache library (`test/jit/EcoRunCacheTest.cpp`, target `run-eco-run-cache-test`)

| case | what it shows |
|---|---|
| `HotKindHeader` | `encodeHeader(HotUnit, ...)` decodes with kind `HotUnit`; kinds 0 and 4 are refused (`"kind"`) |
| `HotKindKeys` | `entryKey(HotUnit, c, lines)` differs from `entryKey(CodeUnit, c, lines)` and `entryKey(DataUnit, c, lines)` for the same content and lines; `entryKey(CodeUnit, ...)` and `entryKey(DataUnit, ...)` of a fixed engine digest equal golden hex values computed on the tree before step 2 (tier-0 keys unchanged) |
| `HotKindMismatch` | an entry written as `CodeUnit` under a `HotUnit` key's path is rejected (`rejected:kind`) and unlinked |
| `HotStoreAndHit` | `linked(HotUnit key, TierUp, copy)` stores (after `waitIdleForTest`); `lookup` of the same key hits; the report has `linked\thot\t...\ttier\tmiss`, `store\thot`, `hit\thot\t...\ttier`; `counters().tierHits == 1`, `speculativeHits == 0` |
| `EngineKeyTierUnchanged` | `computeEngineKey` on the same inputs with `ECO_RUN_TIER=on`, `ECO_RUN_TIER=off`, `ECO_RUN_TIER_HOT_MS=0` and `ECO_RUN_TIER_TEST_SYNC=1` in the environment gives one digest (the variables are run-only); the same inputs with the base lowering lines of `-O0` and `-O2` give two (the base level is keyed, Design 3) |
| `HotRecordLines` | after `linked` of one `CodeUnit` and one `HotUnit` key, the record has a `hot <key> <head>` line; a second `Cache::open` reads the record (prefetch count 2); `lastRunHeads(CodeUnit)` excludes the hot head and `lastRunHeads(HotUnit)` returns it |

### Engine (`test/jit/JitTierCacheTest.cpp`, `build/test/test --filter JitTierCache`)

Each case runs in a forked child (the engine and the code map live until the process ends), loads
a small `llvm.func` program with `LoadOptions{optLevel = 0, speculate = Off, jitThreads = 3, tier
= On, tierHotNs = 0}` and `ECO_JIT_UNIT_MAX_OPS=0` (one function per unit), calls `markMainStarted`
and `entry()`, and waits for tier work with a poll on `lazyTotals()` (`tierPublished +
tierAbandoned` equal to the eligible unit count, at most 60 s), as `JitToolingTest.cpp`'s
`parkedScenario` polls `specFatal`. If tiering resolves off for `platform`, `membarrier` or
`timer` the case prints `SKIP` with the reason; any other off reason fails it.

The cases call `loadProgram` directly, so they set the engine's plain option fields
(`LoadOptions::tierSelect`, `tierSync`, `tierDrainLimit`; index 3.1) and never an
`ECO_RUN_TIER_TEST_*` variable: those are read only by the test hosts (`EcoTierTesting.h`, index
3.1 "test-build switch"), not by `loadProgram`, so setting one in the child's environment would
change nothing.

| case | what it shows |
|---|---|
| `coldStoresAfterPublish` | every `linked` call with kind `HotUnit` has why `TierUp`, runs on compile thread 0 (R-A) and comes after that unit's `publishHot` (the fake records the order of the engine's publication hook, passed in `LoadOptions::publishHooks`, and `linked`); `HotUnit` stores == `tierPublished`; every stored facts' bodies start with `__eco_hot.`; `CodeUnit` request lines and module digests are the same as in a run with tiering off (the fake's key ignores the engine key, so this shows only that tiering changes no tier-0 unit module or request; the engine key is checked by the cache library's `EngineKeyTierUnchanged`) |
| `abandonedNotStored` | with a code slab of `kTierSlabReserve` + 1 MiB, rounded up to whole MiB and within 1..2048 MiB (set through `LoadOptions::engine.codeSlabBytes`, `EcoJIT.h:116`; `codeSlabBytesFromEnvironment`'s range, `CodeSlab.h:51-54`), derived from the constant so a frozen reserve other than 64 MiB keeps the case meaningful: once the program's tier-0 objects are linked less than `kTierSlabReserve` is free and every tier link is refused: `tierAbandoned > 0`, no `HotUnit` store, no `loadFailed`, `entry()` result unchanged. The case first asserts that the free slab after `markMainStarted` is below `kTierSlabReserve` (else the setup, not the engine, is wrong) |
| `warmHits` | two children on one fake-cache directory: the second's `HotUnit` lookups are all hits, its `HotUnit` misses 0, `tierPublished` equal to the first's, no `lowerUnitModule` at `kTierUpLevel` (counted through 06's `tierLowered`, or a `unitBegins` hook that records reasons, whichever 06 provides), `entry()` results equal |
| `lookupsOnlyAfterHot` | with `LoadOptions::tierSelect` set to a one-head list (the option field; no environment variable): `HotUnit` keys are computed only for that head and only after the test set its "main started" flag; a control run with `tierSelect` empty computes keys for every eligible unit (the field has an effect) |
| `preLinkPrefixRefusesTier0` | the fake answers a `HotUnit` lookup with the same unit's stored `CodeUnit` entry (object and facts): `loadFailed` is called with "the facts name __eco_body.<f> for member <f>", the unit is lowered afresh in the same job, published, and the fresh object stored |
| `hitRunsHotObjectRefusal` | the fake answers a `HotUnit` lookup with a real tier-1 entry whose object gained a global data symbol (built by re-emitting the module with one extra external global; facts unchanged, so prefix and bodies pass): `loadFailed` is called with `hotObjectRefusal`'s text, the unit is lowered afresh in the same job, published and the fresh object stored; a second variant adds an `.init_array` section instead |
| `linkFailureDeletesAndAbandons` | the fake answers a `HotUnit` lookup with a real tier-1 entry whose facts gained an unknown external name (re-encoded with `encodeUnitFacts`): `publishHot` refuses it, `loadFailed` is called once, the unit is `Abandoned`, nothing is stored for it, `entry()` result unchanged |
| `hitDiagnosticsSilent` | a hit whose facts carry `diagnostics = "warning: injected\n"`: nothing of it reaches stderr |
| `noStatsRows` | with `LoweringStats` on, a run whose tier-ups all hit adds no count to `"  cache digest"`, `"  cache lookup"`, `"  cache check"` beyond the tier-0 lookups' (compared with the same run under tiering off) |

### E2E (`test/eco-run/run_cache_test.py`, run by `run-eco-run-tests`)

`TierCacheRun.elm`: computes a fixed result through a few functions of separate units (a `List`
fold, a `String` build, a record update), prints it, `Process.sleep 3000`, prints `done`. The sleep
gives the tier jobs (each a few milliseconds at `-O2` for such units) and the cache's writer time
before exit; with `ECO_RUN_TIER_HOT_MS=0` every unit is queued at its publication.

| case | what it shows (holds whatever was stored, as the surviving cases of that script do) |
|---|---|
| `tier-store-after-publish` | one run (`-O0 --speculate=off`, `ECO_RUN_TIER=on ECO_RUN_TIER_HOT_MS=0`, `ECO_RUN_UNIT_LOG`): every `store` of kind `hot` follows a `linked` of the same key with why `tier` and reason `miss`; every event of kind `hot` has why `tier`; every unit with a `linked hot` event has a `tier` row with outcome `hot` in the unit log; the run's output is the untiered run's |
| `tier-warm` | up to three runs on one cache directory (`--tier-eco-run` with `ECO_RUN_TIER_HOT_MS=0 ECO_RUN_TIER_TEST_SYNC=1` when given, so every eligible unit is tiered inside its first demand pause and its store is queued early in the run, else eco-run): in each run after the first, every `hot` lookup whose entry file existed before the run is a `hit`, links with why `tier`, and its unit's `tier` row has `cache` = `hit`; outputs identical in every run. It prints `tier-warm: <h> tier hits of <n> tier-ups in run <k>` and passes vacuously only when no hot entry was ever stored (it then prints `tier-warm: nothing stored`) |

`deterministic-keys`, `speculation-store-after-link` and the other cases of the script must stay
green unchanged.

### Existing suites

`check-run-cache-env` (no new `ECO_*` variable is read by this step), `run-eco-unit-digest-test`,
`build/test/test --filter 'JitObjectEvents|JitSpec|JitLazy'`, `run-eco-run-tests` (all cases).

## Acceptance criteria

1. `JitTierCache/warmHits`: the second run tiers every unit the first run tiered, all from the
   cache (`HotUnit` misses 0), with identical results.
2. `JitTierCache/coldStoresAfterPublish` and `abandonedNotStored`: tier-1 entries are stored only
   for published tier-ups, only after `publishHot`, never for an abandoned one.
3. `run_cache_test.py` `tier-store-after-publish` and `tier-warm` pass; the gate log records
   `tier-warm`'s hit count (expected above 0 on an unloaded machine; reported, not a veto).
4. Tier-0 keys and entries unchanged: `HotKindKeys`' golden values; the AOT object hashes and a
   tier-0 unit object of `exit_code.mlir` at `-O0` and `-O2` byte-identical to the step's start.
5. `run-eco-run-cache-test`, `check-run-cache-env`, `run-eco-run-tests` green; every engine leg of
   the index's "Gates per step" green, including the forced legs.
6. JITC_001 and JITC_003 amended with six fields each; JITC_004 not used.

## Invariants and documentation

**JITC_001** (`JitCache`), amended. Replace the sentence "An entry holds the object of one code
unit or of the data unit of the lazy engine (under JITLink one entry per data slice eco-data.<k>)
together with the unit's facts (...) that linkAndPublish needs." by:

> An entry holds the object of one code unit, of the tier-1 re-lowering of one code unit (kind hot,
> plans/eco-run-tiering.md, CGEN_107), or of the data unit of the lazy engine (under JITLink one
> entry per data slice eco-data.<k>) together with the unit's facts (body names and GC-leaf report
> and external names and the warnings its lowering printed) that linkAndPublish or publishHot needs.

Replace "together with the entry kind and the content digest (BLAKE3 of the unit module printed in
generic form ...)" by "together with the entry kind (code, data or hot) and the content digest
(BLAKE3 of the unit module printed in generic form with locations and nothing elided: the same
module object that is then lowered, for a hot entry the tier-1 unit module cloned with the split
facts the tier-up uses, so the hidden visibility of its declarations and its import copies are
covered)". Replace "Run-only settings (--eager --jit-threads --speculate ECO_RUN_SPECULATE
ECO_JIT_EAGER ECO_RUN_UNIT_LOG) are not keyed." by "Run-only settings (--eager --jit-threads
--speculate --tier ECO_RUN_SPECULATE ECO_RUN_TIER ECO_RUN_TIER_HOT_MS ECO_JIT_EAGER
ECO_RUN_UNIT_LOG) are not keyed. Under eco-run --optimize --tier and ECO_RUN_TIER choose the base
level (-O0 tiered or -O2), and the base level is keyed through the engine key's lowering lines, so
the run's entries change with them although they are not keyed themselves." Replace "the facts
decode and name the unit's bodies and the object defines them" by "the facts decode and name the
unit's bodies with the request's body prefix (__eco_body. or __eco_hot.) and the object defines
them, and a hot entry's object passes the hot-object check (no initialiser and no data and no global
symbol but its bodies, CGEN_107) on every hit". After "... lowered afresh on the same
thread (M33g).", add: "A hot entry is looked up only in its unit's tier job after main and after
the unit became hot. One whose facts or pre-link check fail is deleted and the unit lowered afresh
in the same tier job. One whose publishHot fails is deleted unless the slab or its tier reserve was
full, and that tier-up is abandoned (HEAP_106). A hot hit is published as ABI-stable because only
ABI-stable tier-1 objects are stored, and its warnings are never printed." Source field gains
`test/jit/JitTierCacheTest.cpp`.

**JITC_003** (`JitCache`), amended: the sentence "A unit lowered or found by a speculative job
(sub-plan 06) is queued for storing only when its first call linked it, so a unit that is never
called is never stored." is followed by "A tier-1 object (kind hot) is queued for storing by
compile thread 0 only after publishHot redirected its unit's slots, so an abandoned or cancelled
tier-up is never stored.", and the source field gains `test/jit/JitTierCacheTest.cpp`. The whole
row after the change (one line in the file; six `;`-separated fields; no `;` inside a field; the
unchanged parts of the description are elided here as `[...]` and are copied verbatim from the
current row, `invariants.csv:971`):

```
JITC_003;Runtime;JitCache;enforced;ECO-RUN CACHE STORE (plans/eco-run-jit-13-warm-start-cache.md). An entry is one file under the cache directory, [...] A unit lowered or found by a speculative job (sub-plan 06) is queued for storing only when its first call linked it, so a unit that is never called is never stored. A tier-1 object (kind hot) is queued for storing by compile thread 0 only after publishHot redirected its unit's slots, so an abandoned or cancelled tier-up is never stored. Compile threads only enqueue and never wait for the writer. [...] or is a symlink is rejected;runtime/src/jit/EcoRunCache.cpp, runtime/src/jit/EcoLazyEngine.cpp, runtime/src/jit/EcoRunDriver.cpp, test/jit/EcoRunCacheTest.cpp, test/eco-run/run_cache_test.py, test/jit/JitTierCacheTest.cpp
```

Neither text contains a `;`; both rows keep six fields (step 6 checks with `awk -F';'`).

**JITC_004** stays reserved and unused (the amendments fit).

**Docs.**
- `docs/eco-run.md`, "The object cache": add "With tiering on, a unit that is compiled again at
  `-O2` because it is hot has an entry of its own; a later run uses it once that unit is hot again
  in that run, never before. `ECO_RUN_CACHE_REPORT` marks these lines `hot` and `tier`."
- `docs/eco-run.md`, the `--verbose` description if it quotes the cache line: the new form.
- `plans/eco-run-jit-13-warm-start-cache.md`: no edit (a landed plan); this plan is its successor
  for the hot kind.
- `design_docs/theory/backend/native-drivers.md`: none here (10 updates it for the series).

## Gates

Per the index, Part 5 "Gates per step", each once, stdout and stderr to a file under
`/tmp/ecorun/tier/07/`, read from there, never re-run to see more:

1. The new tests (steps 1, 3, 5) red, then green.
2. `cmake --build build --target test` then `build/test/test` (JIT E2E and the `test/jit` unit
   tests), `build/test/stress-test`, one tiny-nursery `stress-test` run.
3. `cmake --build build --target run-eco-run-tests`.
4. `cmake --build build --target run-eco-run-cache-test`, `check-run-cache-env`,
   `run-eco-unit-digest-test`.
5. AOT objects hash-identical to the step's start (the series' AOT hash check).
6. Forced legs (from 06 on): the engine legs again with `ECO_RUN_TIER=on ECO_RUN_TIER_HOT_MS=0`
   (`ECO_RUNNER_FLAGS=--tier=on`) on the test build with `ECO_RUN_TIER_TEST_SYNC=1` (index Part 5,
   R-B), once under `ECO_GC_WALK_CHECK=1`, each program passing the test hosts' check "tier-1 code
   ran" (`tierEntries >= 1`, `tierFirstCallsTier0 == 0`; `tier_eligible=0` exempt and listed); the
   one drain-at-exit leg (`ECO_RUN_TIER_TEST_DRAIN=1` without sync, check `tierPublished >= 1`);
   and once **with a cache directory**
   (`run-eco-run-tests` already passes one in its cache cases; for the JIT E2E suite, whose host
   takes no cache, the forced leg is unchanged). The release binary forced without drain once.

`full`, Gate B2, `run-jit-run-e2e-gc`, `ECO_HEAP_VALIDATE`, `--target bootstrap`, the static musl
check and other platforms only on the user's go. If they are owed when the targeted legs are green,
this plan lands `partial` with `remaining` naming them.

No file under `runtime/src/allocator/` changes.

## Risks and fallbacks

| risk | sign | what to do |
|---|---|---|
| a hit costs the tier facts and stage 1 anyway, so warm tiered runs gain less than warm tier-0 runs | 09's warm rows | expected (Design 1); caching the tier split facts is a later plan |
| a stored tier-1 object that is stale for another unit's edit | none expected: its import copies are in the digested module | `JitTierCache` and 13's `edit-reuse` logic; if a stale hit were ever seen, the module digest is wrong, not this step |
| the cache fills with two entries per hot unit | cap reached sooner; LRU evicts tier-0 entries of cold units | 1 GiB default holds about 850 tier-1 objects beside the self-build's tier-0 entries (UNVERIFIED size: 00 records the switched units' `-O2` object bytes); 09 reports cache bytes; raise nothing in this step |
| the slab-reserve refusal cannot be told from a bad object | an entry deleted after a reserve refusal | Design 5's prefix constant |
| E2E `tier-warm` vacuous under load | it prints `nothing stored` | the engine test is the deterministic proof; the gate log records the E2E count |
| 06's tier row writer has no place for the cache value | the column stays `none` | add the per-unit `tierCache` atomic (Design 6) |

## Contract changes

Applied to the index on 2026-12-18 (review E, Part 10): 06's per-unit `tierLowered_` slot is widened
to `{lowered, cacheKey, entry, copy, cache}` so `publishHotUnit` on thread 0 can call `loadFailed` /
`cache->linked` and fill the `tier` row's `cache` column (index 3.1, engine tier flag row). Every
other name is in index 3.1 and 3.6.

## Open questions for the master

Ruled in the index, 2026-12-18 (Part 9):

1. **Retry a failed cached publish:** no. The entry is deleted (unless the refusal was the slab or
   the tier reserve) and the tier-up abandoned (Design 5; index 3.4).
2. **`tier-warm`:** best-effort E2E with the engine test `JitTierCache/*` as the proof; no
   test-build "wait for the cache writer" variable (the drain of `ECO_RUN_TIER_TEST_DRAIN` waits
   for tier jobs, not for the writer, and stores racing exit is JITC_003's rule).

## Index issues

1. "A cache entry that fails twice": resolved in the index, 2026-12-18.
2. A hit still pays stage 1 and the facts: resolved in the index, 2026-12-18.
3. `abiStable` for a hit: resolved in the index, 2026-12-18.
4. No cache rows from tier jobs: resolved in the index, 2026-12-18.
5. The last-run record's `hot` lines: resolved in the index, 2026-12-18.
6. `whyName` spelling: resolved in the index, 2026-12-18 (06 adds `tier`).
7. The `tier` row's own `cache` value: resolved in the index, 2026-12-18.
8. Row 07's "done means": resolved in the index, 2026-12-18.

## Notes

Step 0, 2026-12-19: what landed differently in 02-06, phase 6.5 and its follow-up.

- `kUnitRequestFields` is 5 (`moduleName, owned, bodyPrefix, lowering, counting`), not 3. Both
  later fields are keyed by a line only when not default. A tier-1 request never counts.
- `preLinkCheck` already compared with `request.bodyPrefix + request.owned[k]` (02 did it).
- `lowerHot`, `publishHotUnit`, `tierLowered_` (`std::optional<LoweredUnit>` per unit), the
  `dropped` callback and `logTierRow` (cache column fixed `none`) as the plan assumes.
- `whyName(TierUp)` was already `tier`.
- A tier-0 object that is not `abiStable` was already never stored (06, `publishHeldWith`).
- The slab-reserve refusal read "the code slab has <n> bytes free, and the link of up to ...".
- Sync mode tiers the units published before `main` inside `scheduler_->markMainStarted()`,
  which runs before `mainStartedFlag_` is set: the plan's "main started" guard needs a flag of
  its own (`tierLookupsOpen_`).
- Since user ruling U6 the default detector counts, so with tiering on the tier-0 request lines
  carry `counting=entries+loops`: the plan's assertion "tier-0 request lines are the same as in a
  run with tiering off" holds only without that line.

## As built (2026-12-19)

**Part A (not in this plan): user ruling U6.** `--tier=on` detects by `count-loops` in every
host. Recorded in `plans/eco-run-tiering-06x5-counting-detector.md`, last addendum.

**Part B, as designed, with these differences.**

1. `LazyEngine::TierJob {lowered, entry, copy, cache}` is the per-unit slot (the plan's record;
   the key is `entry.key`). It carries the whole `LoweredUnit` on a hit and on a miss.
2. `tierLookupsOpen_` (set in `markMainStarted` before the scheduler is told) is the guard, not
   `mainStartedFlag_` (see Notes).
3. The store copy is taken in `lowerHot` directly (object copy plus `encodeUnitFacts`), not
   through `storeCopies`, before the diagnostics are cleared, so a stored tier-1 entry keeps its
   warnings as a tier-0 one does.
4. `kTierSlabReserveRefusal` = "the code slab's tier reserve: " and begins the refusal's reason
   (after `publishHot`'s own "tier-1 object of unit <u> refused: "). A failed publish of a hit
   deletes the entry unless the text has that or `CodeSlab::kExhaustedPrefix`, or memory ran out
   before the link (added: the object is not at fault there either).
5. `kindFromName` beside `kindName` (both in `EcoRunCache.cpp`) is the one mapping the last-run
   record uses in each direction.
6. `--verbose`: `eco-run: cache: <n> hits (<s> speculative, <t> tier), ...`.
7. Tests. `test/jit/JitTierCacheTest.cpp` has the plan's nine cases plus
   `storeFollowsPublication` (the order of the publication hook and `linked`, split out of
   `coldStoresAfterPublish`) and `tierZeroAbiUnstableNotStored` (the cache-store half 06 left).
   They use one in-memory recording cache and run both runs of a warm case in one child.
   Differences from the plan's table: `coldStoresAfterPublish` compares tier-0 request lines
   without the `counting=` line (Notes); `abandonedNotStored` uses a slab of half the reserve (as
   06's `SlabReserveAbandons` does) and also shows that a cached object refused for the reserve
   keeps its entry; `warmHits` warms under `count-loops` and runs under `count` as its second
   detector (no signal needed) instead of counting backend calls; `hitRunsHotObjectRefusal`
   substitutes objects compiled from IR that define the body plus a global, or plus an
   initialiser; `noStatsRows` compares the statistics rows with the cache's own count of tier-0
   lookups. The engine cases were not seen red first (they passed on their first run, after the
   engine change); the cache library cases were (`HotKindKeys` and the old `HeaderHostile` row
   `kind 3`, which is now `kind 4`).
   `test/jit/EcoRunCacheTest.cpp`: the six cases. `run_cache_test.py`: `tier-store-after-publish`
   and `tier-warm` (`--tier-eco-run`); `test/eco-run/src/TierCacheRun.elm`.
8. Structure asked by `plans/eco-run-tiering-08x5-loop-swapping.md` ("Requires of 07"): the
   hot-object check and the store take the bodies from the lowered unit's `bodies`; the
   field-count guard is untouched; `encodeUnitFacts` / `decodeUnitFacts` stay the only reader and
   writer; `TierJob` holds the whole `LoweredUnit`; the `__eco_hot.` assertion in
   `coldStoresAfterPublish` is commented as true of requests without loop entries. One site
   still compares a body name with `bodyPrefix + owned[k]`: `preLinkCheck` (13 and 02's, shared
   by both tiers), beside `publishHot`'s own check (03's). Phase 8.5's L1 changes those two.
9. Invariants: JITC_001 and JITC_003 amended (six fields each); JITC_004 unused.

**Figures** are in the step report (`/tmp/ecorun/tier-build/reports/step07.md`).
