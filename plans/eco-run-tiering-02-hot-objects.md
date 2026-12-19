---
status: partial
updated: 2026-12-18
remaining: "the held gates on the user's go: the whole test binary and stress-test (with the JIT E2E suite), full, bootstrap; everything else is done (As built)"
---

# `eco run` tiering 02: tier-1 unit objects in the backend (unused by the engine)

Step 02 of the series indexed in `plans/eco-run-tiering.md` (the index; Part 2 row 02, Part 3.1,
3.6, 3.7, Part 4 D5/D6/D13, Part 7 hand-off row 02). Where this plan and the index disagree on a
name, a constant or a contract rule, the index wins; the disagreements found while writing are in
"Index issues" at the end.

"Verified" means read in the code on 2026-12-18. **UNVERIFIED** marks what was not checked.

---

## Goal

Make the backend able to produce the **tier-1 object** of a code unit, and prove it is the object
the series wants, without the engine using it yet:

1. `runtime/src/jit/EcoTiering.h` exists with `eco::jit::kTierUpLevel = 2`.
2. The body prefix is a field: `UnitRequest::bodyPrefix` and `LazyUnitNames::bodyPrefix`, default
   `eco::kLazyBodyPrefix` (`"__eco_body."`), alternative `eco::kHotBodyPrefix` (`"__eco_hot."`);
   every literal `"__eco_body."` in product code moves to the constants.
3. `hotUnitRequestFor(plan, u, lowering)` gives the tier-1 request: level `kTierUpLevel`, prefix
   `kHotBodyPrefix`, module name `eco-hot-<head>`.
4. The tier-1 unit module is extracted with split facts built at `kTierUpLevel` (D13 (a)) through
   the existing `buildSplitFacts` / `buildUnitModuleFor`; no new EcoSplit API.
5. Every lowering checks each member's final ABI against its translated ABI (D6 (a)) and reports
   `LoweredUnit::abiStable` / `LoweredUnit::abiChanged`, without changing the object.
6. A tier-1 lowering refuses an object that defines data, an initialiser or any global symbol other
   than its bodies (CGEN_107's "no data, no initialiser").
7. The cache key's field-count guards classify the new fields; tier-0 key lines stay byte-equal.
8. `eco-native-lower-check --hot-unit=<head>` (and `--hot-all`) dumps tier-1 objects.

**Tier-0 objects and AOT objects stay byte-identical.** Tiering stays off (nothing calls the new
request in the engine).

### Non-goals

- Anything in the engine beyond moving two literals to the constants: no second fact set in
  `LazyEngine`, no tier state, no link while the mutator runs, no slot redirect (03, 06).
- The cache kind `CachedKind::HotUnit`, the tier-1 key's kind and digest (07); 02 only makes
  `bodyPrefix` a keyed field.
- Cross-lowering ABI hashes stored in objects or facts (D6 (b), rejected).
- Changing `ObjectLoweringOptions` (no new field: the level is already there, the prefix belongs
  to the request).
- `-O1` as tier level (D5; 09).

---

## Depends on / provides

### Depends on

- Step 01 done (its verdicts do not gate this step, U3; index Part 2). Nothing 01 builds is used: its patch is never landed (D11).
- D13 = (a) as recommended (00 confirms). Under (b) see Design 8.

### Provides (exact names later steps use)

| name | where | used by |
|---|---|---|
| `runtime/src/jit/EcoTiering.h`, `eco::jit::kTierUpLevel` (`inline constexpr unsigned`, value 2) | new header, no includes | 03, 05, 06, 07, 09 add to it |
| `eco::kLazyBodyPrefix`, `eco::kHotBodyPrefix` (`inline constexpr char[]`) | `runtime/src/codegen/EcoObjectLowering.h` | 03, 06, 07, 08 |
| `UnitRequest::bodyPrefix` (`std::string`, default `kLazyBodyPrefix`, keyed when not the default) | `EcoUnitLowering.h` | 06, 07 |
| `eco::hotUnitRequestFor(const UnitPlan &, uint32_t u, const ObjectLoweringOptions &)` | `EcoUnitLowering.h` | 06, 07 |
| `LazyUnitNames::bodyPrefix` (`std::string`, default `kLazyBodyPrefix`) | `EcoBackend.h` | (internal) |
| `LoweredUnit::abiStable` (`bool`, default `false`), `LoweredUnit::abiChanged` (`std::vector<std::string>`, public names, member order) | `EcoUnitLowering.h` | 06 (abandon if false), 07 (set on a hit) |
| `eco::memberAbiSignature(const llvm::Function &) -> std::string` | `EcoUnitLowering.h` | tests; 06's `--verbose` text if wanted |
| `eco::hotObjectRefusal(llvm::MemoryBufferRef object, llvm::ArrayRef<std::string> bodies) -> std::string` (empty: acceptable) | `EcoUnitLowering.h` | `lowerUnitModule`; 07's pre-link check of a `HotUnit` hit |
| tier-1 unit module = `buildUnitModuleFor(module, tierFacts, plan, u)` with `tierFacts` from `buildSplitFacts(module, p.imports, p.leafMaxOps, p.soloThreshold)`, `p = splitFactsParamsForLevel(kTierUpLevel)` | existing API | 06 (builds `tierFacts` once, index 3.3 rule 12), 07 (digests that module) |
| `eco-native-lower-check --hot-unit=<head>` (repeatable) and `--hot-all` | `EcoNativeLowerCheck.cpp` | 06, 09, developers |
| invariant CGEN_107 (new), CGEN_106 (amended) | `design_docs/invariants.csv` | all |

---

## Current state (verified 2026-12-18)

### Unit lowering

- `UnitRequest` has three fields, `moduleName`, `owned`, `lowering`
  (`runtime/src/codegen/EcoUnitLowering.h:51-55`). `unitRequestFor` sets the module name
  `"eco-unit-" + plan.index.functions[unit.members[0]].name` and the members' LLVM names
  (`EcoUnitLowering.cpp:97-106`); `IndexedFunction::name` records `main` as `eco_main`
  (`EcoUnitPlan.h:47`).
- `LoweredUnit` holds `object`, `bodies` (`"__eco_body.<n>"` per member), `gcReport`,
  `externalNames`, `moreObjects`, `diagnostics` (`EcoUnitLowering.h:61-76`). No ABI field.
- `buildUnitModuleFor(module, facts, plan, u)` takes the facts as an argument and calls
  `cloneUnitModule` with `hiddenProgramDecls = true` (`EcoUnitLowering.cpp:115-135`). So
  extracting with another fact set needs no new function.
- `lowerUnitModule` (`EcoUnitLowering.cpp:205-307`): translates with the request's module name
  (`:240-241`; translation takes no level), enters the backend stage (`:251`), renames `main` to
  `eco_main` (`:253-254`), makes the target machine at `request.lowering.optLevel` (`:258-263`),
  fills `PartitionWorkerInfo::exports` and `LazyUnitNames::owned` from `request.owned`
  (`:267-270`), runs `runEcoBackend` (`:291`), and builds `LoweredUnit` from the buffer and the
  renaming's outputs (`:299-306`). The `llvm::Module lm` is alive until the function returns.
- The partition worker makes every export external and hidden before the `$cap` prepass
  (`EcoBackend.cpp:5583-5590`), so owned functions are non-local while LLVM optimises (the base of
  14 A.4's ABI argument).
- `LazyUnitNames` has three fields, `owned`, `bodies`, `externalNames` (`EcoBackend.h:279-287`).
  `renameLazyUnitBodies` builds `"__eco_body." + n` (`EcoBackend.cpp:974`), fails the unit if an
  owned function has no definition (`:968-973`) or the body name is taken (`:976-979`), creates
  the hidden stub declaration `n` with the body's type, convention and attributes (`:980-985`),
  and moves non-callee uses to it (`:988-994`). It runs after optimisation and before emission
  (`EcoBackend.cpp:5832-5837`, followed by `applyLazyCallForms` and `collectExternalNames`).
- The call census adds `llvm.global_ctors` inside `emitObjectTo` (`EcoBackend.cpp:404, 421-425`),
  i.e. at emission, when `ECO_CALL_CENSUS` is set (`:200-209`). Unit objects put initialisers in
  `.init_array` (`unitCodegenOptions`, `EcoUnitLowering.cpp:83-95`).

### Split facts and levels

- `SplitFactsParams { imports, leafMaxOps, soloThreshold }` (`EcoSplit.h:156-160`);
  `splitFactsParamsForLevel(l)` gives no imports and no solo stamps at 0, and `$cap` imports
  (unless `ECO_CAP_INLINE_MAX_INSTS=0`), leaf imports and solo stamps above 0
  (`EcoSplit.cpp:945-953`). `buildSplitFacts(module, imports, leafMaxOps, soloThreshold)` reads the
  module without changing it (`EcoSplit.h:176-182`). Whether it may run while other threads call
  `cloneUnitModule` on the same module is **UNVERIFIED** (the header promises "reads only" for
  `cloneUnitModule`, `EcoSplit.h:223-224`, and nothing about `buildSplitFacts` in parallel with
  it); step 1 adds a test.
- `buildSplitFacts` is **not serial today** (verified 2026-12-18, Part 10 B2): `computeSplitFacts`
  fans its op counting, solo-site counting and `$cap` fold checks out with `eco::forEachChunk`
  (`EcoSplit.cpp:395, 434, 462`), and `symgraph::build` does the same (`EcoSymbolGraph.cpp:193`);
  `forEachChunk` (`Passes/EcoParallel.h:39-55`) runs `mlir::parallelFor` over up to
  8 x numThreads chunks whenever the context has multithreading on, which the JIT's context has
  (`EcoProgramLoader.cpp:154`). The pool workers do not inherit a tier thread's nice. 06 adds the
  serial variant (index 3.3 rule 12, R-C); results do not depend on the chunking (each chunk
  writes only its own indices), so the serial facts equal the parallel ones.
- `cloneUnitModule` adds the solo stamp, the passthrough `function-inline-threshold`, to **owned**
  clones as well as import copies when the facts mark them solo (`EcoSplit.cpp:589-591, 597-599`).
  So the owned definitions of a tier-0 (`-O0` facts) and a tier-1 (`-O2` facts) unit module differ
  by that function attribute; their types, conventions and parameter attributes do not.
- The engine builds one fact set at the base level (`EcoLazyEngine.cpp:266-271`) and extracts
  with it (`:393-394`); requests come from `unitRequestFor` (`:758`).
- `buildUnitPlan(module, maxOps)` has no level (`EcoUnitPlan.h:95`); `Unit::pinned`
  (`EcoUnitPlan.h:71`); `units[0]` is `__eco_init_globals`' unit (`:79`).

### Literal uses of the prefix in product code

`EcoBackend.cpp:974` (renaming), `EcoLazyEngine.cpp:449` (cache pre-link check:
`l.bodies[k] != "__eco_body." + request.owned[k]`), `EcoLazyEngine.cpp:1142` (the per-unit check:
no object references `__eco_body.*` it does not define). Comments elsewhere
(`EcoStubBlock.h:9`, `EcoBackend.h:276, 282`, `EcoUnitLowering.h:16, 63`). Tests and
`run-eco-run-tests.sh` match `__eco_body.` in tooling output; they stay as they are.

### Cache key guards

`EcoUnitLoweringKey.cpp:27-64`: `kUnitRequestFields = 3`, `kLazyUnitNamesFields = 3` with
`static_assert(fieldCount<...>)`; `appendUnitRequestKey` writes `moduleName`, `owned` and the
`lowering.*` lines (`:136-150`). `EcoUnitDigestTest.cpp:222-239` (`KeyFieldCounts`) asserts 8
request lines for a default request. `LoweredUnit` has no guard; `encodeUnitFacts` writes bodies,
GC report, external names and diagnostics (`EcoUnitDigest.cpp:130-143`), so a decoded hit has no
ABI result.

### Object refusals today

`EcoJIT.cpp:455-468` (`refusedInitSection`, file-local) refuses `.ctors*`, `.preinit_array*`,
`.init_array.<n>` and `__mod_init_func` at link; plain `.init_array` is linked and run by the
engine (`EcoLazyEngine.cpp:1177-1187`). Nothing refuses a unit object that defines a global
symbol other than its bodies. Whether today's unit objects define any such symbol (for example a
stack-map anchor) is **UNVERIFIED**; step 5's test establishes it.

### Tools and tests

- `eco-native-lower-check <in.mlir> -O<l> --out=<dir> [--unit-max-ops=<n>] [--units=<k,...>]
  [--jit-inline-tls]` writes `plan.txt`, `unit-<k>.o`, `data.o`, `stubs.bin`, `stubs.txt`
  (`EcoNativeLowerCheck.cpp:1-25, 91-119, 195-251`); built `EXCLUDE_FROM_ALL`
  (`runtime/src/codegen/CMakeLists.txt:1692-1705`), with `runtime/src/jit` on its include path.
- `EcoNativeDriverStatic` (holds `EcoUnitLowering.cpp`, `EcoBackend.cpp`) has `runtime/src` as a
  private include directory (`CMakeLists.txt:763-781`); `EcoBackend.cpp:6` already includes
  `../jit/JitExternalNames.h`, the precedent for `EcoUnitLowering.cpp` including
  `../jit/EcoTiering.h`.
- `test/jit/EcoSplitUnitModuleTest.cpp` has the synthetic program (`step$cap` import-copied above
  `-O0`) and the `Prepared` fixture (`:29-149`). `JitLazy/Diagnostics` lowers one unit in a forked
  child (`JitLazyTest.cpp:292-324`). Suites are registered in `test/main.cpp:1320-1350` and listed
  in `test/CMakeLists.txt:172-184`. `JitTestSupport::compileIR` makes an object from IR text
  (`test/jit/JitTestSupport.hpp:37-60`).
- LLVM 24 (`/opt/llvm-mlir/include/llvm/Config/llvm-config.h:70`) has
  `llvm::Attribute::isABIAttr(AttrKind)` (`llvm/IR/Attributes.h:166`), true for `byval`, `byref`,
  `inalloca`, `inreg`, `nest`, `noext`, `preallocated`, `signext`, `alignstack`, `sret`,
  `swifterror`, `swiftself`, `swiftasync`, `zeroext` (`Attributes.td`, the `ABIAttr` property);
  `align` is not an ABI attribute there (`Attributes.td:83`).

### Invariants read

CGEN_072 (GC-leaf stamps: MLIR producer by default, the per-partition LLVM fixpoint under
`ECO_GCFREE_MLIR=0`), CGEN_103 (flavour fields; unchanged here), CGEN_106 (eight fields, stray
`;` in its text, `invariants.csv:964`). No CGEN_107 exists (verified).

---

## Design

### 1. Where the prefix lives

The prefix is a property of the request, not of the options: `ObjectLoweringOptions` is "one
value per run" for most fields and is keyed by `appendObjectLoweringKey` in the engine key too;
the prefix differs per request in one run. So `UnitRequest::bodyPrefix` (keyed in the request
lines), copied by `lowerUnitModule` into `LazyUnitNames::bodyPrefix`, which `renameLazyUnitBodies`
uses. `EcoBackendJob` gains nothing (its 18-field guard stays).

`lowerUnitModule` accepts exactly the two constants and refuses anything else (`"unknown body
prefix"`); it refuses `kHotBodyPrefix` for a request with no owned function (the data unit). The
set of body prefixes is closed, so the engine's "references a body it does not define" check
(`EcoLazyEngine.cpp:1142`) can name both.

Constants in `EcoObjectLowering.h` (namespace `eco`), as the index fixes:

```cpp
// The names of a lazy unit's bodies (CGEN_106): tier 0 `__eco_body.<n>`, tier 1 `__eco_hot.<n>`
// (CGEN_107). Reserved: no program symbol starts with either.
inline constexpr char kLazyBodyPrefix[] = "__eco_body.";
inline constexpr char kHotBodyPrefix[] = "__eco_hot.";
```

### 2. `EcoTiering.h`

```cpp
//===- EcoTiering.h - eco-run's tiering constants and policy --------------===//
// plans/eco-run-tiering.md. Created by step 02; later steps add their constants,
// TierPolicy, TierOff and resolveTierPolicy (05; 06 adds checks).
#ifndef ECO_TIERING_H
#define ECO_TIERING_H
namespace eco::jit {
// The level of every tier-1 lowering and of the tier split facts (D5, CGEN_107).
inline constexpr unsigned kTierUpLevel = 2;
} // namespace eco::jit
#endif
```

No includes, so codegen (`EcoUnitLowering.cpp`, `EcoNativeLowerCheck.cpp`) can include it as
`../jit/EcoTiering.h` / `EcoTiering.h` without a new library dependency. `EcoUnitLowering.h`
does not include it (test files include `EcoUnitLowering.h` by relative path and do not all have
`runtime/src/jit` on their include path).

### 3. The tier-1 request

```cpp
// Returns the tier-1 request for code unit `u` of `plan` (CGEN_107): the members of
// `unitRequestFor`, module name `eco-hot-<head public name>`, body prefix `kHotBodyPrefix`, and
// `lowering` with `optLevel` = `eco::jit::kTierUpLevel` (every other field unchanged: one flavour,
// cap, TLS form per run). `u` must be a code unit that is not pinned; the data unit has no tier 1.
UnitRequest hotUnitRequestFor(const UnitPlan &plan, uint32_t u,
                              const ObjectLoweringOptions &lowering);
```

It calls `unitRequestFor` and overrides three fields, so the members are the same by
construction. It does not check `pinned` (it returns a value, not an `Expected`); the engine's
eligibility (06, index 3.2 `Ineligible`) and the tool (Design 7) do.

### 4. The tier-1 unit module (D13 (a))

No new code path: the caller builds a second `SplitFacts` with
`splitFactsParamsForLevel(kTierUpLevel)` over the same frozen module and calls
`buildUnitModuleFor(module, tierFacts, plan, u)`. The tier-1 module then has exactly the import
copies and solo stamps a lazy `-O2` run's module of that unit has, and the same owned definitions
as tier 0 except the solo stamp attribute. `EcoUnitLowering.h`'s header comment gains one
paragraph saying so; no helper is added (two lines at each of three call sites: the tool, the
tests, 06's tier thread). When the base level's params equal the tier params (base level 1..3),
the caller reuses the base facts: the tool does (Design 7), 06 should (Open question 3).

Rejected: an `EcoSplit` function "clone with the import copies of level l" (would duplicate the
fact computation per unit); extracting tier 1 with base facts (D13 (b), Design 8).

### 5. The ABI check (D6 (a))

`memberAbiSignature(const llvm::Function &f)` returns a canonical text of:

- the function type (printed), the calling convention number, the GC name (`f.hasGC() ?
  f.getGC() : ""`);
- for the return value and each parameter, in order: every attribute `a` of that slot with
  `llvm::Attribute::isABIAttr(a.getKindAsEnum())`, printed with its value or type
  (`Attribute::getAsString()`), sorted by kind; plus the `align` attribute of that slot when the
  slot also has `byval`, `byref`, `sret`, `inalloca` or `preallocated` (there it fixes the stack
  layout; elsewhere it is a hint RS4GC or the optimiser may change).

Using LLVM's own `isABIAttr` (verified present) instead of a hand list keeps the set right when
LLVM adds one; the list in 14 A.4 is that set minus `noext` and `alignstack`.

In `lowerUnitModule`, right after `main` is renamed to `eco_main` (`EcoUnitLowering.cpp:253-254`),
record `memberAbiSignature` of each `request.owned` function that `lm` defines (a missing one is
left out; the renaming fails that unit later as today). After `runEcoBackend` returns success,
for each `k`, look up `lm->getFunction(names.bodies[k])` and compare; a difference (or a missing
recorded signature) appends `request.owned[k]` to `abiChanged`. `abiStable = abiChanged.empty()`.
Reading only: the object bytes do not change (step 4's hash check proves it).

The check runs at every level, tier 0 included, as CGEN_107 says; at tier 0 its result is not
used (the engine does not read it in 02; Open question 1). The data unit has no members:
`abiStable = true`.

Why this is enough (D6 (a)): the owned definitions of both unit modules are cloned from the same
frozen function and differ only in the solo stamp (function attribute); translation has no
level; so their translated signatures are equal. If each lowering's final signature equals its
translated one, tier 1's final ABI equals tier 0's. Step 1's test checks the equal-translation
premise on every test unit, not only the conclusion.

`LoweredUnit::abiStable` defaults to `false` (fail closed): `decodeUnitFacts` does not set it, so a
cached object reads as "unknown". At tier 0 nobody reads it; 07 must set it on a `HotUnit` hit
(only stable objects are stored). `encodeUnitFacts` does not change (no facts version bump, no
invalidation).

Rejected: (b) hashes recorded at tier 0 and compared at tier 1 (index D6 (b): a facts version
bump and a cross-object dependency for no extra safety); aborting the lowering on a difference
(the index fixes a flag; 06 maps it to `Abandoned`).

### 6. Tier-1 objects define no data and no initialiser

`hotObjectRefusal(object, bodies)` parses the object (`llvm::object::ObjectFile`) and returns the
first reason found, or empty:

- a section named `.init_array`, `.fini_array`, `.ctors`, `.dtors`, `.preinit_array` or a
  prioritised variant (`<name>.<n>`), `__mod_init_func` or `__mod_term_func`: `"initialiser
  section <name>"`;
- a defined, non-local symbol (flags `SF_Global`, not `SF_Undefined`) whose name is not one of
  `bodies` (with the Mach-O `_` prefix, as `objectSymbolName`, `EcoLazyEngine.cpp:414-420`):
  `"defines <name>, not a body"`;
- an object that does not parse: `"does not parse: <text>"`.

`lowerUnitModule` calls it after emission when `request.bodyPrefix == kHotBodyPrefix` and fails
the unit with `LoweringError(Backend, "<module>: tier-1 object refused (CGEN_107): <reason>")`.
06 maps every `lowerUnitModule` error to `Abandoned` (index 3.2, 3.4).

Why a symbol check: a tier-1 object is linked into the same JIT dylib as its tier-0 object (03).
Any global symbol both define would be a duplicate definition at 03's link; any data it defined
would be a second copy of program state. Bodies have different names by construction; the check
makes "nothing else" a checked fact. If the first run of step 5's test finds a legitimate extra
symbol in today's unit objects (UNVERIFIED, for example a stack-map anchor), the allow list gains
that name with the reason in a comment, and CGEN_107's text says so.

Why after emission and on the object, not on `llvm.global_ctors` in the module: the census adds
its constructor inside `emitObjectTo` (`EcoBackend.cpp:421-425`), and 07's pre-link check of a
cached tier-1 object can call the same function on bytes. Cost: one section and symbol scan of a
small object.

Under `ECO_CALL_CENSUS` every tier-1 lowering is therefore refused; 06 turns tiering off up front
with reason `census` (index 3.1), so this refusal is the backstop.

### 7. `eco-native-lower-check`

New options:

- `--hot-unit=<head>`, repeatable: `<head>` is a unit head's public name as `plan.txt` prints it
  (`eco_main` for main). A name that is not a head is an error naming its unit's head; a pinned
  unit is an error (`"pinned: never re-lowered (CGEN_107)"`).
- `--hot-all`: every code unit that is not pinned.

When either is given, the tool builds the tier facts (`splitFactsParamsForLevel(kTierUpLevel)`;
reused when equal to the base params), lowers each chosen unit with `hotUnitRequestFor` (in the
same thread pool as the tier-0 units) and writes:

- `<dir>/hot-<k>.o`: the tier-1 object (not written when refused);
- `<dir>/hot-<k>.txt`: `module`, `level`, `bodies` (one per line), `abi_stable 0|1`,
  `abi_changed` (names), `import_copies_tier0 <n>` and `import_copies_tier1 <n>` (counts of
  `available_externally` functions in the two unit modules), `refused <reason>` if refused;
- one summary line on stdout: `hot: units <n> lowered <n> refused <n> abi_unstable <n>
  import_copies tier0 <n> tier1 <n>`.

Exit status 1 if any chosen unit failed to lower, was refused or is not `abiStable`. Tier-0
output is unchanged (same files, same bytes, same exit rules). Usage text and the header comment
gain the two options.

### 8. Under the other options of the user's decisions

- **D13 (b)** (tier 1 extracted with the base facts): the code of this plan is unchanged except
  where the tier module comes from: the tool and tests extract with the base facts; the test
  `JitHot/TierFactsImportCopies` asserts the tier-1 module **equals** the tier-0 module (printed)
  instead of carrying more import copies; `JitHot/SameCodeAsLazyO2` is dropped (it would compare
  against lazy `-O2` on `-O0` facts, which only a scratch build has); CGEN_107 says "the base
  split facts" and drops "its code equals that run's code"; the "done means" item "tier-1 module
  has the import copies lazy `-O2` has" is replaced by "equals the tier-0 module".
- **D6 (b)**: `LoweredUnit` gains a per-member hash vector instead of `abiStable`/`abiChanged`;
  `encodeUnitFacts` gains a section and its header version, so every cache entry is invalidated
  once; 06 compares before `publishHot`. Not recommended.
- **D5 = `-O1` for dev**: `hotUnitRequestFor` gains a `level` parameter (step 10 adds it with `LoadOptions::tierLevel`, after the user's ruling; 09 measures `-O1` with a scratch binary only); the key
  already distinguishes levels.

---

## Implementation steps

Scratch and logs under `/tmp/ecorun/tier/02/`. Build tree `/work/build` (preset `build`). Every
command once, output to a file, read from there. No two heavy jobs at once.

### Step 0: baselines before any edit

1. `cmake --build build --target eco-native-lower-check eco-boot-native 2>&1 | tee
   /tmp/ecorun/tier/02/s0-build.txt`; copy the tool to `/tmp/ecorun/tier/02/before/`.
2. Tier-0 objects: for `P` in `Bench`, `HttpEcho` (`/work/build/eco-system-examples/P.mlir`,
   present today; the target that builds them is UNVERIFIED) and `l` in 0, 2:
   `before/eco-native-lower-check P.mlir -O$l --out=/tmp/ecorun/tier/02/t0-before/P-O$l`; then
   `sha256sum` of every `unit-*.o`, `data.o`, `stubs.bin`, `plan.txt` into `t0-before.sha`.
3. AOT objects: copy `/tmp/ecorun/r1/aot-hash.sh` to `/tmp/ecorun/tier/02/aot-hash.sh` (Bench
   and HttpEcho, open and closed world, `-O0` and `-O2`, unsplit `-O2`) and run it into
   `aot-before.sha`.

### Step 1: tests first

Write the tests of "Tests" below (new file `test/jit/JitHotUnitsTest.cpp`, suite `JitHot`; the
additions to `EcoSplitUnitModuleTest.cpp` and `EcoUnitDigestTest.cpp`). Move
`syntheticProgram` from `EcoSplitUnitModuleTest.cpp` into `test/jit/JitTestSupport.hpp`
(`JitTestSupport::syntheticProgram`, unchanged text) so both files use it. Register the suite in
`test/main.cpp` (beside `JitLazy`, `test/main.cpp:1330`), declare `registerJitHotUnitsTests` in
`test/jit/JitTests.hpp`, add the file to `test/CMakeLists.txt` (after `jit/JitLazyTest.cpp`,
`:176`).

Check: `cmake --build build --target test` fails to compile on the missing names
(`kHotBodyPrefix`, `hotUnitRequestFor`, `abiStable`, `memberAbiSignature`, `hotObjectRefusal`,
`UnitRequest::bodyPrefix`). Record the error lines in `s1-red.txt`. The characterisation test
`EcoSplitUnitModule/tier facts build alongside extraction` uses only existing API: build it alone
first (comment out the new file in the list for that build, then restore) and run
`build/test/test --filter EcoSplitUnitModule`; it is expected to pass, because it pins an
assumption 06 relies on (index 3.3 rule 12). If it fails, stop: that is a finding for 06 and the
index, not something 02 fixes.

### Step 2: constants and `EcoTiering.h` (no behaviour change)

- Add `kLazyBodyPrefix`, `kHotBodyPrefix` to `EcoObjectLowering.h` (Design 1).
- Create `runtime/src/jit/EcoTiering.h` (Design 2). No CMake change (header only).
- Replace the literal at `EcoBackend.cpp:974` by `names.bodyPrefix` (Step 3 adds the field; in
  this step use `kLazyBodyPrefix`), and at `EcoLazyEngine.cpp:449` by `request.bodyPrefix`
  after step 3 (in this step `kLazyBodyPrefix`).
- `EcoLazyEngine.cpp:1142`: refuse a reference to a name starting with either constant (same
  error text, `CGEN_106` kept; add `CGEN_107`).
- Comments naming `__eco_body.` in `EcoBackend.h:276, 282`, `EcoUnitLowering.h:16, 63` say "the
  request's body prefix (`__eco_body.` at tier 0, `__eco_hot.` at tier 1)".

Check: builds; `eco-native-lower-check` hashes of step 0.2 identical (`t0-s2.sha` vs
`t0-before.sha`, `diff` empty).

### Step 3: the prefix field, the tier-1 request, the key

- `UnitRequest`: add `std::string bodyPrefix = kLazyBodyPrefix;` after `owned` with the comment
  "`kLazyBodyPrefix` (tier 0) or `kHotBodyPrefix` (tier 1, CGEN_107); keyed when not the default".
- `LazyUnitNames`: add `std::string bodyPrefix = kLazyBodyPrefix;` (input) first.
  `EcoBackend.h` then needs `EcoObjectLowering.h` (already in the include set of
  `EcoUnitLowering.h`; add the include to `EcoBackend.h` if it lacks it). `renameLazyUnitBodies`
  uses `names.bodyPrefix + n`; its error texts say "lazy unit" as today.
- `lowerUnitModule`: refuse an unknown prefix and the hot prefix with empty `owned` (Design 1)
  before translation; set `names.bodyPrefix = request.bodyPrefix`.
- `hotUnitRequestFor` in `EcoUnitLowering.cpp` (Design 3), including `../jit/EcoTiering.h`.
- `EcoLazyEngine.cpp:449`: `request.bodyPrefix + request.owned[k]`.
- `EcoUnitLoweringKey.cpp`: `kUnitRequestFields = 4` with the comment "bodyPrefix: keyed, a line
  only when it is not kLazyBodyPrefix (tier-0 lines unchanged)"; `kLazyUnitNamesFields = 4` with
  "bodyPrefix: UnitRequest::bodyPrefix (keyed)". `appendUnitRequestKey` appends
  `bodyPrefix=<escaped>` after `owned` only when `request.bodyPrefix != kLazyBodyPrefix`. The
  lines stay injective: no other line starts with `bodyPrefix=`, and its absence means the
  default.

Check: `run-eco-unit-digest-test` (new cases `HotRequestKey`, `Tier0RequestLinesUnchanged` pass,
`KeyFieldCounts` still 8); `JitHot/RequestNames` passes; tier-0 hashes identical (`t0-s3.sha`).

Recommended over a key-version bump (index 3.6's other option): no cached tier-0 entry changes
key, and the build ID changes with the binary anyway.

### Step 4: the ABI check

- `memberAbiSignature` in `EcoUnitLowering.cpp`, declared in `EcoUnitLowering.h` (forward-declare
  `llvm::Function`).
- `LoweredUnit`: `bool abiStable = false;` and `std::vector<std::string> abiChanged;` with
  comments (Design 5, including "not set by `decodeUnitFacts`").
- `lowerUnitModule`: record after `:254`, compare after `runEcoBackend` (Design 5).

Check: `JitHot/AbiSignature`, `JitHot/LowerBothTiers` (ABI parts) pass; tier-0 hashes identical
(`t0-s4.sha`).

### Step 5: the tier-1 refusal

- `hotObjectRefusal` in `EcoUnitLowering.cpp` (Design 6); `#include "llvm/Object/ObjectFile.h"`
  (`LLVMObject` is already linked into `EcoNativeDriverStatic`, `CMakeLists.txt:785-797`).
- `lowerUnitModule` calls it for hot requests after emission.

Check: `JitHot/HotObjectRefusal` and the "no refusal on the corpus" part of
`JitHot/LowerBothTiers` pass. If the corpus part shows an extra symbol in every unit (the
UNVERIFIED case of Design 6), record it in `s5-extra-symbols.txt`, decide whether it is
legitimate (defined by the backend for every unit, local in meaning), extend the allow list with
a comment, and add it to CGEN_107's text.

### Step 6: `eco-native-lower-check`

Design 7. Check by hand on Bench (Gates, item 2).

### Step 7: invariants and comments

`design_docs/invariants.csv`: add CGEN_107 after CGEN_104 (`:966`), amend CGEN_106 (texts below).
Header comment of `EcoUnitLowering.h` (stage 1 and the renaming paragraph) names both prefixes
and the tier-1 module. Check: `awk -F';' '$1=="CGEN_107"{print NF}'` prints 6;
`$1=="CGEN_106"` prints 8.

### Step 8: gates (below), front matter

Set `status: done` (or `partial` with `remaining`), `updated:` today, and add an "As built"
section if anything deviated.

---

## Tests

All new C++ cases lower in a forked child (`ForkedChild::runInChild`, as `JitLazy/Diagnostics`,
`JitLazyTest.cpp:292-324`), so an LLVM fatal error fails the case, not the binary. Fixture
programs:

- **S**: `JitTestSupport::syntheticProgram(60)` (moved, unchanged), unit cap
  `kDefaultUnitMaxOps` and 0. Its `step$cap` is import-copied above `-O0`.
- **R** (real pipeline input, JIT-run fixtures with `-emit=jit` RUN lines, verified):
  `test/codegen/closure_higher_order.mlir`, `closure_recursive.mlir`,
  `call_indirect_many_captured.mlir`, `allocate_closure_large_arity.mlir`,
  `fast_dispatch_pap_prefix.mlir`, and `test/eco-run/mlir/init_globals_gc.mlir`; each through
  `runEcoToLLVMPipeline(closedWorldPipelineOptions())`, `prepareSplitSource`, `buildUnitPlan` at
  `kDefaultUnitMaxOps`. Whether R yields a leaf import copy at `-O2` facts is UNVERIFIED; the
  coverage guard below makes the test say so.

For every fixture: base facts at `-O0`, tier facts at `kTierUpLevel`.

### `test/jit/JitHotUnitsTest.cpp` (suite `JitHot`)

1. **`JitHot/RequestNames`**: for every code unit of S: `hotUnitRequestFor` has the same `owned`
   as `unitRequestFor`, module name `"eco-hot-" + head`, `bodyPrefix == kHotBodyPrefix`,
   `lowering.optLevel == kTierUpLevel`, every other `lowering` field equal to the input's (input
   with `optLevel = 0`, `jitInlineTls` true, `unitMaxOps = 7`, `functionSections` false,
   `dataSliceGlobals = 3`); `unitRequestFor(...).bodyPrefix == kLazyBodyPrefix`.
2. **`JitHot/TierFactsImportCopies`**: for every unit of S and R: the tier module's owned
   functions are the members in member order (same names as the base module's); the tier module
   printed equals the one extracted from an independently built `-O2` fact set (determinism); the
   number of `available_externally` functions summed over S's units is 0 with base facts and
   above 0 with tier facts; and for every owned function the two modules' definitions are equal
   once the `function-inline-threshold` passthrough is removed from both (the "differ only by the
   solo stamp" premise of D6).
3. **`JitHot/LowerBothTiers`**: for every code unit of S and R that is not pinned: lower tier 0
   (`unitRequestFor`, `optLevel = 0`, base facts) and tier 1 (`hotUnitRequestFor`, tier facts).
   Both succeed; `bodies` are `owned` with the respective prefix; `abiStable` on both and
   `abiChanged` empty; translating both unit modules again in the test
   (`translateModuleToLLVMIR`, `main` renamed as `lowerUnitModule` does) gives equal
   `memberAbiSignature` per member; `gcReport.allDefs` and `gcReport.stampedDefs` equal as sets;
   `externalNames` of both contain no name with either prefix; `hotObjectRefusal(tier-1 object,
   bodies)` is empty; the tier-1 object has no symbol named with `kLazyBodyPrefix` and the tier-0
   object none with `kHotBodyPrefix`. Ledger: a `GcLeafLedger` that committed every tier-0 report
   of the program accepts (`check`) every tier-1 report. Coverage guard: over R, at least one
   tier-1 module has an `available_externally` copy of a `$cap` function and at least one of a
   gc-leaf function; if R has no leaf copy, the case fails with "R covers no leaf import copy: add
   a fixture" (the UNVERIFIED item above, made visible). The data unit: `lowerUnitModule` with
   `dataUnitRequest` reports `abiStable` true.
4. **`JitHot/SameCodeAsLazyO2`** (D13 (a)'s claim): for every code unit of S, build two objects
   by **independent paths** (Part 10 B8; lowering one tier module twice would only show that the
   code does not depend on names):
   - *lazy -O2*, as a lazy `-O2` run builds it: its own `buildSplitFacts` with
     `splitFactsParamsForLevel(2)`, `buildUnitModuleFor` with those facts,
     `objectLoweringOptionsFor(2)` (`EcoProgramLoader.cpp:66-90`) and `unitRequestFor` (lazy
     prefix);
   - *tier 1*, as the engine builds it: the base `-O0` run's options, a second fact set with
     `splitFactsParamsForLevel(kTierUpLevel)`, and `hotUnitRequestFor`.
   The claim rests on three facts this test pins rather than assumes (all verified 2026-12-18):
   in `ObjectLoweringOptions` only `optLevel` depends on the level; the pipeline
   (`closedWorldPipelineOptions()`) and `listChunks` take no level; the fact sets are
   deterministic (test 2). The test first asserts that the two `ObjectLoweringOptions` compare
   equal field by field and that the two tier modules print equal, then compares the code.
   (If `kTierUpLevel` is ever not 2, the lazy side uses `kTierUpLevel`.) For each member `n`, the bytes of section
   `.text.__eco_body.<n>` of the first equal the bytes of `.text.__eco_hot.<n>` of the second;
   every other section with the same name in both has the same size. (Names enter only after
   optimisation, `EcoBackend.cpp:5832`; this checks that nothing name-dependent follows.)
5. **`JitHot/AbiSignature`** (pure, no lowering): build functions in one `LLVMContext` from IR
   text (`parseAssemblyString`): a base `define i64 @f(i32 zeroext %a, ptr addrspace(1) %p)
   gc "eco"`. Different signatures for: another type, another convention (`fastcc`), another GC
   (none), `signext` instead of `zeroext`, `inreg` added, `byval(i64) align 8` versus `byval(i64)
   align 16`, `sret(i64)` added, `noext` added. Equal signatures for: `noundef`, `nonnull`,
   `dereferenceable(8)`, `align 8` on the plain pointer, `alwaysinline`, `"frame-pointer"="all"`,
   `"function-inline-threshold"="15225"`.
6. **`JitHot/HotObjectRefusal`** (pure, `JitTestSupport::compileIR`): IR defining only
   `@__eco_hot.f` gives empty for bodies `{__eco_hot.f}`; plus `@other` (global function) gives
   `defines other, not a body`; plus `@g = global i64 0` gives `defines g, not a body`; plus
   `@llvm.global_ctors` naming a function gives `initialiser section .init_array` or `.ctors`
   (either is accepted: the test's target machine options decide); garbage bytes give `does not
   parse`. A private function or constant (`@x = private constant ...`) is accepted.
7. **`JitHot/RefusedRequests`**: `lowerUnitModule` with `bodyPrefix = "__eco_x."` fails with
   "unknown body prefix"; with `dataUnitRequest` and `bodyPrefix = kHotBodyPrefix` fails; both
   before translation (no object).

### `test/jit/EcoSplitUnitModuleTest.cpp`

8. **`EcoSplitUnitModule: tier facts build alongside extraction`**: `Prepared(200, 0)` with
   `-O0` facts; seven threads extract every unit repeatedly while one thread builds the
   `kTierUpLevel` facts of the same module twice; every extraction equals the serial one, the
   source prints the same, and the two tier fact sets give equal tier modules for every unit.
   Characterisation of index 3.3 rule 12 (passes before 02's code; Step 1). It checks thread
   safety only; it says nothing about cost or priority: today's build fans out over the
   context's pool (Current state, Split facts), so that the tier build stays on the tier thread
   is 06's `JitTier/FactsSerial`, not this test (Part 10 B2). Under TSan it would
   be stronger; `jit-scheduler-tsan` is a standalone project without MLIR, so this stays a
   stress check (Open question 4).

### `test/jit/EcoUnitDigestTest.cpp` (`run-eco-unit-digest-test`)

9. **`HotRequestKey`**: a request equal to `KeyFieldCounts`' but with `bodyPrefix =
   kHotBodyPrefix` gives 9 lines, one `bodyPrefix=__eco_hot.`, and differs from the default's.
10. **`Tier0RequestLinesUnchanged`**: the lines of `{moduleName "eco-unit-x", owned {"x","y"},
    default lowering}` equal a golden string written in the test from today's output (8 lines,
    copied from a run of the unchanged code in Step 0; the test fails if a later change adds a
    line to tier-0 requests).

### Existing suites that must stay green

`JitLazy`, `JitSpec`, `JitObjects`, `JitObjectEvents`, `JitLink`, `JitStub`, `JitTooling`,
`UnitScheduler`, `EcoSplitUnitModule`, `Tls*`, `run-eco-unit-digest-test`,
`run-eco-run-cache-test`, `run-eco-run-tests`, the JIT E2E suite and `stress-test`. No existing
test changes.

---

## Acceptance criteria

1. Every test of "Tests" passes; `JitHot` has 7 cases, the digest test 2 more.
2. Tier-0 objects byte-identical: `eco-native-lower-check` on Bench and HttpEcho at `-O0` and
   `-O2`, every `unit-*.o`, `data.o`, `stubs.bin`, `plan.txt` sha256-equal to Step 0's
   (`diff t0-before.sha t0-after.sha` empty).
3. AOT objects hash-identical to Step 0's (`diff aot-before.sha aot-after.sha` empty).
4. On Bench.mlir and HttpEcho.mlir, `eco-native-lower-check -O0 --hot-all` reports `refused 0`,
   `abi_unstable 0`, every non-pinned code unit lowered, and `import_copies tier1` above
   `import_copies tier0` (which is 0 at `-O0`). The summary lines are recorded in the plan's As
   built section.
5. Tier-0 request key lines byte-equal (test 10); `KeyFieldCounts` unchanged.
6. CGEN_107 has 6 fields, CGEN_106 still 8; their texts are the ones below.
7. No file under `runtime/src/allocator/` changed; no engine behaviour changed (the engine
   neither builds tier facts nor calls `hotUnitRequestFor`).
8. The legs of "Gates" green.

---

## Invariants and documentation

### New row (six fields, no `;` inside a field)

```
CGEN_107;MLIR_Codegen;JitHotUnits;enforced;TIER-1 UNIT OBJECTS (plans/eco-run-tiering.md, plans/eco-run-tiering-02-hot-objects.md). A tier-1 object of a code unit lowers the tier-1 unit module: the unit's owned functions (the same members in the same order as its tier-0 object, because the unit plan has no level, CGEN_106) cloned by buildUnitModuleFor from the frozen module with split facts built at eco::jit::kTierUpLevel (splitFactsParamsForLevel(kTierUpLevel), D13 (a)), so it carries the import copies and solo stamps a lazy run at that level carries and its code equals that run's code of the unit except for symbol names. lowerUnitModule lowers it with the request hotUnitRequestFor gives: the run's ObjectLoweringOptions with optLevel kTierUpLevel, UnitRequest bodyPrefix eco::kHotBodyPrefix and module name eco-hot-<head public name>. Every owned n becomes __eco_hot.n with the renaming, hidden stub declarations and call forms of CGEN_106 (only the prefix differs, through LazyUnitNames bodyPrefix) in the run's object flavour (CGEN_103). It defines no data and no initialiser: lowerUnitModule refuses (an llvm::Error at LoweringStage Backend, through hotObjectRefusal) a tier-1 object that defines a global symbol other than its bodies or has an .init_array .fini_array .ctors .dtors or .preinit_array section (or a prioritised variant) or a __mod_init_func or __mod_term_func section, and refuses the hot prefix for the data unit and any prefix other than kLazyBodyPrefix and kHotBodyPrefix. The data unit and pinned units are never re-lowered (the scheduler's eligibility, plans/eco-run-tiering.md 3.2). Every lowering of a code unit (tier 0 and tier 1) compares each member's final ABI with its ABI right after translation (memberAbiSignature: the LLVM function type, calling convention, GC strategy and, for the return value and each parameter, the attributes llvm::Attribute::isABIAttr names with their values and types, plus align where byval byref sret inalloca or preallocated is present) and reports LoweredUnit abiStable and abiChanged without changing the object. A tier-1 object that is not abiStable is never linked. Translation has no level and the owned definitions of the two unit modules differ only in function attributes (the solo stamp), so equal translated signatures and abiStable on both sides give the tier-1 body the ABI of the tier-0 body. No object references a body of either prefix that it does not define. UnitRequest bodyPrefix is keyed (a key line only when it is not kLazyBodyPrefix, so tier-0 keys and tier-0 objects are unchanged). AOT output is unchanged byte for byte;EcoUnitLowering.cpp|EcoUnitLowering.h|EcoBackend.cpp|EcoBackend.h|EcoObjectLowering.h|EcoNativeLowerCheck.cpp|runtime/src/jit/EcoTiering.h|runtime/src/jit/EcoUnitLoweringKey.cpp|runtime/src/jit/EcoLazyEngine.cpp|test/jit/JitHotUnitsTest.cpp
```

If Step 5 finds a legitimate extra global symbol, the sentence "defines a global symbol other than
its bodies" becomes "... other than its bodies and <name> (<reason>)".

### CGEN_106 amended (keeps its eight fields; no `;` added)

Three replacements inside the existing text (the rest unchanged):

1. In field 5, "cloneUnitModule clones a unit (never moving or changing the source) with
   EcoSplit's import copies and fact check," becomes "cloneUnitModule clones a unit (never moving
   or changing the source) with the import copies of the split facts it is given (the engine's
   base-level facts for tier 0, the facts of kTierUpLevel for a tier-1 unit, CGEN_107) and fact
   check,".
2. In field 5, "and the module name eco-unit-<head>." becomes "and the module name
   eco-unit-<head> (eco-hot-<head> for a tier-1 object, CGEN_107)." and "In each unit object every
   owned function n is renamed __eco_body.n after optimisation" becomes "In each unit object every
   owned function n is renamed after optimisation to the request's body prefix plus n
   (__eco_body.n, or __eco_hot.n in a tier-1 object, CGEN_107)".
3. In field 7, "no code or data stores a body address __eco_body.n except its slot __eco_slot.n"
   becomes "no code or data stores a body address (__eco_body.n or __eco_hot.n) except its slot
   __eco_slot.n".

"a unit's object depends only on its unit module and the lowering options" stays true (the
request, including the prefix, is the lowering options in that sentence's sense; 13 keys both).
The sentence "the slot holds the lazy entry until the unit is published, then the body" is 03's
to amend (HEAP_105).

### CGEN_103 (check only)

The flavour fields are unchanged; a tier-1 object uses the run's flavour, `jitInlineTls`
included (`hotUnitRequestFor` copies `lowering`). No text change.

### Documentation

Code comments only (`EcoUnitLowering.h` header and declarations, `EcoBackend.h` `LazyUnitNames`,
`EcoObjectLowering.h` constants, `EcoTiering.h`, the tool's usage). User docs
(`docs/eco-run.md`, `docs/options.md`) describe nothing a user can reach yet: 08 and 10 own them.

---

## Gates

Each once, output under `/tmp/ecorun/tier/02/`, `ECO_HOME=/tmp/eco-home-work`, `ulimit -c 0`, one
test binary at a time:

```sh
B=/work/build; O=/tmp/ecorun/tier/02
cmake --build $B --target test stress-test eco-run eco-native-lower-check eco-unit-digest-test 2>&1 | tee $O/g-build.txt
$B/test/test --filter JitHot 2>&1 | tee $O/g-jithot.txt
$B/test/test --filter EcoSplitUnitModule 2>&1 | tee $O/g-split.txt
cmake --build $B --target run-eco-unit-digest-test 2>&1 | tee $O/g-digest.txt
$B/test/test --filter Jit 2>&1 | tee $O/g-jit.txt            # every Jit* suite
$B/test/test --filter Tls 2>&1 | tee $O/g-tls.txt
$B/test/test --filter UnitScheduler 2>&1 | tee $O/g-sched.txt
$B/test/test 2>&1 | tee $O/g-test.txt                           # JIT E2E suite included
$B/test/stress-test 2>&1 | tee $O/g-stress.txt
ECO_HEAP_CONFIG=/work/test/support/heap-tiny-nursery.json $B/test/stress-test 2>&1 | tee $O/g-tiny.txt
cmake --build $B --target run-eco-run-tests 2>&1 | tee $O/g-eco-run.txt
cmake --build $B --target run-eco-run-cache-test 2>&1 | tee $O/g-cache.txt
```

Then:

1. Tier-0 hashes: Step 0.2 with the new tool into `t0-after.sha`; `diff` empty.
2. `eco-native-lower-check $P.mlir -O0 --hot-all --out=$O/hot-$P` for Bench and HttpEcho, stdout
   to `$O/hot-$P.txt`; acceptance 4.
3. AOT hashes: `$O/aot-hash.sh $O/aot-after $O/aot-after.sha`; `diff` with `aot-before.sha`
   empty.
4. A census spot check: `ECO_CALL_CENSUS=1 eco-native-lower-check Bench.mlir -O0
   --hot-unit=eco_main --out=$O/census` exits 1 and `hot-1.txt` (or the unit of `eco_main`) says
   `refused initialiser section .init_array`; the tier-0 objects of the same run are written
   (tier 0 unchanged under the census).

The exact behaviour of `--filter` (substring of suite or case name) is UNVERIFIED; if `Jit`
does not select every `Jit*` suite, run them by name.

**Not run without the user's go:** `full`, Gate B2 (`run-aot-e2e`, `run-jit-run-e2e`),
`run-jit-run-e2e-gc`, `ECO_HEAP_VALIDATE`, a bootstrap, the static musl Docker check. Nothing in
this step touches `runtime/src/allocator/` (no `tla-canary`). If the targeted legs are green and
the full gate is owed, the step lands `partial` with `remaining: "full gate and bootstrap on the
user's go"`.

---

## Risks and fallbacks

| risk | how it shows | what to do |
|---|---|---|
| tier-0 objects change (an accidental IR change in the ABI recording) | Step 2-5 hash checks | the check only reads; find the write (for example a `getFunction` creating a declaration: use `lm->getFunction`, never `getOrInsertFunction`) |
| today's unit objects define a global symbol other than bodies | `JitHot/LowerBothTiers` refusal on the corpus | Design 6's allow-list rule; CGEN_107 names it |
| tier-1 code differs from lazy `-O2`'s for name reasons | `JitHot/SameCodeAsLazyO2` | find the name-dependent step after renaming (emission, section order); if it is benign layout only, relax the test to "same size per section" and restate CGEN_107's "code equals" sentence; report to the index (D13's premise) |
| `buildSplitFacts` is not safe alongside `cloneUnitModule` | test 8 fails | stop; finding for 06 (build tier facts before any compile thread extracts, or under a lock) and the index rule 12 |
| owned definitions differ beyond the solo stamp between fact sets | test 2's stripped comparison | D6 (a)'s premise is wrong; report; D6 (b) becomes necessary |
| GC-leaf reports differ between tiers under `ECO_GCFREE_MLIR=0` (the per-partition LLVM fixpoint sees import copies, CGEN_072) | not exercised by the default tests | Open question 2; 06 may turn tiering off under that variable |
| R has no leaf import copy | test 3's coverage guard | add a fixture with a small gc-leaf callee in another unit (synthetic, as S) |
| ABI attribute set of LLVM changes (an `ABIAttr` added) | none needed: `isABIAttr` follows LLVM | none |

---

## Contract changes

None beyond index 3.1, which lists every name this step creates with 02 as owner.
`hotUnitRequestFor` gains a `level` parameter only if the user rules D5 = `-O1` for dev, and then
step 10 adds it (index D5).

## Open questions for the master

Ruled in the index, 2026-12-18 (Part 9):

1. **Tier 0's `abiStable`:** 06 prints one `--verbose` line for a tier-0 unit that is not
   `abiStable`; no failure.
2. **`ECO_GCFREE_MLIR=0`:** no new `TierOff` reason; `publishHot` (03) commits a tier report to the
   `GcLeafLedger` only after `check` passes, and a refusal abandons that tier-up.
3. **Base `-O1`:** 06 reuses the base facts when `splitFactsParamsForLevel` gives the same params
   as `kTierUpLevel`'s.
4. **TSan for `buildSplitFacts` against `cloneUnitModule`:** no MLIR TSan target is built.
   Concurrent clones already run today on speculative threads; test 8 and a reading of
   `buildSplitFacts` settle the facts build. If either shows a write to shared module or context
   state, that is a blocking finding to bring back to the index before 06.
5. **CGEN_106's "then the body":** 03 amends it with the tier-1 redirect (index 3.7).

---

## As built (2026-12-18)

Everything in "Goal" is built and its tests pass; the series' held gates are not run (front
matter). Scratch is under `/tmp/ecorun/tier-build/step02/` (the brief's location; the plan says
`/tmp/ecorun/tier/02/`). Rulings acted on: R-B5 (scratch and kept inputs under
`/tmp/ecorun/tier-build/`), R-B7 (the "Current state" line numbers and hashes are stale and were
re-found in the code). No ruling changes this step's design; D13 = (a) and D5 (`kTierUpLevel` 2)
stand as step 00 left them.

### Results

- Tier-0 objects: `eco-native-lower-check` on Bench and HttpEcho at `-O0` and `-O2`, 13,934 files
  (`unit-*.o`, `data.o`, `stubs.bin`, `plan.txt`), sha256-equal before and after.
- AOT objects: the ten objects of `aot-hash.sh` sha256-equal before and after.
- `--hot-all` at `-O0` (acceptance 4), and the compiler as a third program:

  | program | summary line |
  |---|---|
  | Bench | `hot: units 6652 lowered 6652 refused 0 abi_unstable 0 import_copies tier0 0 tier1 3873` |
  | HttpEcho | `hot: units 309 lowered 309 refused 0 abi_unstable 0 import_copies tier0 0 tier1 138` |
  | the compiler (`eco-compiler-boot.mlir`) | `hot: units 74818 lowered 74818 refused 0 abi_unstable 0 import_copies tier0 0 tier1 42762` |

- Census spot check: `ECO_CALL_CENSUS=1 ... --hot-unit=eco_main` exits 1, `hot-1.txt` says
  `refused initialiser section .init_array`, and the 6,652 tier-0 objects are written.
- The UNVERIFIED items: `buildSplitFacts` runs safely beside `cloneUnitModule` in the stress test
  (test 8; no TSan); today's unit objects define **no** global symbol but their bodies (no allow
  list was needed); R yields one `$cap` and one gc-leaf import copy at tier facts (the guard
  passes, thinly); tier-1 and lazy `-O2` function sections are byte-equal (124 sections of S);
  `--filter` matches a substring of the case name; which target builds the example MLIR files was
  not looked up (they were present).

### Deviations from this plan

1. **Order of work.** The code was written before the tests, so there is no red build record
   (Step 1's `s1-red.txt`), and test 8 was first run with the product code in place (it uses no
   new API).
2. **`hotObjectRefusal` refuses one thing more:** a non-empty writable section of an ELF object
   (`writable data section <name>`), checked after the symbols. Design 6 checked named data only;
   a local mutable global would have been a second copy of state with no symbol to see. No unit
   of Bench, HttpEcho or the compiler has one. CGEN_107 says so.
3. **Member order.** `cloneUnitModule` keeps the *source's* order, not member order, so test 2
   asserts "the tier module owns exactly the members, in the order the tier-0 module has them",
   and CGEN_107 says "the same members", not "in the same order" (the request's `owned` and the
   object's `bodies` are in member order in both tiers).
4. **Test 2's "import copies above 0"** holds for S with one function per unit only: under the
   default cap S is one unit that owns `step$cap`. Asserted for `S cap 0`.
5. **Test 4** uses `objectLoweringOptionsFor(LoadOptions)` (its real signature) for both sides
   and skips `.strtab` in the size comparison (it holds the names). Linux only (ELF section
   names).
6. **Test 7** also covers the end-to-end refusal: under `ECO_CALL_CENSUS=1` the tier-0 lowering
   of a unit succeeds and its tier-1 lowering fails with `tier-1 object refused (CGEN_107):
   initialiser section`.
7. **Tests 5 and 6** have a few more cases than listed (return attribute, GC strategy name,
   attribute position, byval type; weak and constant globals, an undefined reference, a second
   body). `noext` is compared against a plain parameter (it cannot be added to `zeroext`).
8. **Test 10's golden lines** were written from the key code, not copied from a run of the
   unchanged binary; the change to `appendUnitRequestKey` is one conditional line, and the 8-line
   `KeyFieldCounts` result is unchanged.
9. **`hot-<k>.txt`** writes one `body <name>` line per member (not a `bodies` block), adds
   `object_bytes`, and writes `failed <text>` for a lowering failure that is not a refusal.
   `--hot-unit` of a name that is not a function is an error too.
10. **CGEN_107** gained three sentences over the planned text (the writable-section refusal, "under
    `ECO_CALL_CENSUS` no tier-1 object is made", "a unit read from the cache has abiStable
    false"). The `awk` check of CGEN_106 prints 8 before and after.
11. **Gates.** Run: `JitHot` (7 of 7), `--filter Unit` (51 of 51, with the three
    `EcoSplitUnitModule` cases), `--filter Jit` (96 of 96), `--filter Tls` (46 of 46),
    `run-eco-unit-digest-test` (13 PASS), `run-eco-run-tests` (109 cases, 0 failed),
    `run-eco-run-cache-test` (39 passed). Not run (held by the series' brief): the whole
    `build/test/test`, `stress-test` (both heap configurations), `full`, bootstrap.

### Not covered

- No test makes `abiChanged` non-empty through the backend (no pass of today's pipeline changes a
  non-local function's ABI, and no fault injection was added); the comparison is tested through
  `memberAbiSignature` and the positive path only.
- Mach-O and COFF: `hotObjectRefusal`'s section names and `_` prefix are written for them and not
  run.

### Figures (not gates)

Object bytes (the `.o` files, ELF overhead included), tier 0 at `-O0` against tier 1 at `-O2`:
Bench 22,951,968 and 16,396,360 (0.714); HttpEcho 1,625,200 and 1,087,456 (0.669); the compiler
265,106,080 and 201,440,592 (0.760). Tool wall for both tiers of every unit on 12 CPUs: Bench
7.5 s, HttpEcho 0.5 s, the compiler 81.4 s (834.6 s user, peak RSS 3.53 GiB), taken with other
work finished but not load-gated.

The untiered path, long self-build with the rebuilt stock `eco-run` (`558645efa3774ba3`), step
01's `off-O<l>-opt-long` command, 12 CPUs, load below 1.5 at each start, output equal to the
compiler MLIR in every run: `-O2` 147.84 s and 141.71 s (step 01: 142.92 s, 143.06 s; step 01's
binary re-run between the two in this session: 143.70 s); `-O0` 150.41 s (step 01: 148.84 s,
150.27 s). The first `-O2` run started within two minutes of the end of the 81 s tool run above and is the slow one;
the repeat and the control do not show a slowdown.

---

## Index issues

1. "Owned definitions are cloned identically": resolved in the index, 2026-12-18.
2. Init-section refusal has no contract name (`hotObjectRefusal`): resolved in the index,
   2026-12-18.
3. `abiStable` of a cache hit: resolved in the index, 2026-12-18.
4. Risk row "gc-leaf stamps differ between levels": resolved in the index, 2026-12-18.
5. Namespace of `kTierUpLevel`: resolved in the index, 2026-12-18.
6. Tool option set (`--hot-all`): resolved in the index, 2026-12-18.
7. "Real units": resolved in the index, 2026-12-18.

---

## UNVERIFIED items (to be settled by the step)

- Whether `buildSplitFacts` may run concurrently with `cloneUnitModule` on one module (test 8).
- Whether today's unit objects define global symbols other than their bodies (test 3, Design 6).
- Whether the fixture list R yields a leaf import copy at `-O2` facts (test 3's guard).
- That tier-1 and lazy `-O2` function sections are byte-equal (test 4).
- The exact `--filter` matching of `build/test/test`.
- Which target builds `build/eco-system-examples/{Bench,HttpEcho}.mlir` (present, dated
  2026-12-17).
