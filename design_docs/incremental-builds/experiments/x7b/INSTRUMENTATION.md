# X7b instrumentation: owner census with key ownership

X7b extends X7 (`/work/design_docs/incremental-builds/exp-x7-owner-scoped-mono-soundness.md`).
It measures ownership by spec key (rule K) next to X7's rule R. For both rules it measures:
- owner validity against the import graph;
- per-owner reachability;
- duplication;
- settles per owner and the consumers of a link-time settle;
- number-taint reads across owners.

The compiler side only dumps raw facts. All tables are computed offline.

## Files

| File | What |
|---|---|
| `/tmp/x7k/x7b-owner-census.diff` | Patch against pristine origin/master `7d2b5e8`. It applies with `git apply -p1` from the repo root. The new file `OwnerCensus.elm` is included. |
| `compiler/src/Compiler/Monomorphize/Solver/OwnerCensus.elm` | New module: the dump, the canonical seed keys, rules R/K/Ks, and the settle re-runs |
| `Engine.elm` | `OwnerCensus` record in `LssStats.ownerCensus`, plus these hooks: `enqueueSpec` / `enqueueSpecKeyed` (edges and creation demands), `lookupCallMemo` (memo-hit edges), `harvestSuperTableExcept` (harvest twin), `markFlexCtorSpec`, `ocLicense`, `isScalarVarStatic` |
| `LssInfer.elm` | `ocLicenseAt` / `ocLicenseKernel`, and the hook in `kernelCallBoundary` |
| `Monomorphize.elm` | `monomorphizeWithCensus` (the old entry is a wrapper around it), settle stages split into named lets, `ocSeed` in `seedSpec`, and the kernel-alias license census in `processItem` |
| `Builder/Generate.elm` | Reads `ECO_INC_OWNER_CENSUS`, writes the dump, adds `["cost",…]` lines (inliner `computeCost` on the pruned mono graph), and writes `<path>.imports.jsonl` |
| `MonoOpt/InlineSimplify.elm` | Exposes `computeCost` |
| `/tmp/x7k/analysis/analyze.py` | Offline analysis. Run `python3 -I analyze.py <dump> [--imports F] [--eco-home DIR] [--per-spec out.tsv]` or `--self-test`. |
| `/tmp/x7k/analysis/run-small.sh`, `run-bench.sh` | Stage-1 (stock Elm JS) smoke runs |
| `/tmp/x7k/analysis/smoke-native.sh` | Native smoke run, using variant `x7b` built by `/tmp/x7k/bin/build-eco.sh x7b /tmp/x7k/src-x7b` |
| `/tmp/x7k/inputs/x7-counterexample/` | X7's two-module program (`src/X7CtorOwnerTest.elm`) |
| `/tmp/x7k/inputs/x7b-keyowner/` | New three-module program (`src/KeyOwnerTest.elm`, `K.Base` ← `K.Mid` ← main). It has non-generic functions that receive callers' lambdas (`twiceI`, `Op`) and functions that return their own lambdas (`mkAdd`, `pick`). |
| `/tmp/x7k/inputs/benchmarks/` | A copy of `examples/benchmarks`, 86 modules (entry `src/Bench.elm`) |

The other inputs are the compiler's own source (`/tmp/x7k/bin/compile-self.sh`) and `examples/benchmarks`.

## How to run

```bash
# any instrumented eco, solver engine (the default); LSS on for the settle sections
ECO_INC_OWNER_CENSUS=/tmp/out/census.jsonl  eco make src/Main.elm --output=out.mlir
#  -> /tmp/out/census.jsonl  and  /tmp/out/census.jsonl.imports.jsonl
python3 -I /tmp/x7k/analysis/analyze.py /tmp/out/census.jsonl \
    --eco-home /tmp/x7k/eco-home/<ver>/packages [--per-spec /tmp/out/per-spec.tsv]
```

- **Off by default.** If the variable is unset or empty, nothing changes.
- **Census needs an MLIR output.** It only runs on the typed (MLIR) path with the solver engine. With
  `ECO_MONO_ENGINE=subst` or `diff` there is no census.
- **Self-compile.** Use `/tmp/x7k/bin/compile-self.sh /tmp/x7k/variants/x7b/bin/eco <tag>` with
  `ECO_INC_OWNER_CENSUS` exported (the scripts pass the environment through).
- **Package sources.** `--eco-home` must point at the package cache that was used, for package-internal
  imports. The imports file also records each package's directory, so `--eco-home` is only a
  fallback.

## Dump format (one JSON value per line)

| Line | Fields |
|---|---|
| `["meta",{…}]` | `mainModule`, `lss`, `maxSpecsPerGlobal`, `specs`, `joinRounds`, `retranslations`, `modules` (owner index order) |
| `{"t":"s",…}` | One per registry entry of the **drained** state (pre-settle, pre-merge SpecIds). See the spec-line table below. |
| `["canon", "mod.name", kind, sigMemo, [norm keys]]` | The canonical seed keys of a non-generic global, normalized (see rule K) |
| `["e", r, c, code, n]` | Enqueue edge, deduplicated with count. `r` is the requester spec (`-1` outside any item, which means the main module). `code`: 0 created, 1 identical hit, 2 no-op join, 3 changed join, 4 call-memo hit (no enqueue); `+8` if the demand was budget-widened. |
| `["root","main"/"flags"/"port", spec(, name)]`, `["seed", spec]` | Program roots (port roots are incoming-port decoders) and seeded specs |
| `["mem", mid, tag, module, name(, [modules])]` | Member table (final). Tags: `g` provisional global, `G` ground global, `c` ctor, `p` pap (`name/k`), `k` kernel, `a` accessor, `l` lambda (`name` = raw source lambda id; the list holds every module whose post-pre-mono node holds that lambda) |
| `["use", mod, [mods]]` | TOpt dependency graph between modules (node dep sets), all nodes |
| `["hv", spec, [keys]]` | Harvest event: non-static MVar keys the item's store marked `number` |
| `["lic", spec, flipped, [keys]]` | Kernel-license check mentioning harvested keys. `flipped` means the full table and the static-only table disagree. Covers both `LssInfer.kernelCallBoundary` and `processItem`'s kernel-alias check. |
| `["mv", spec, [[key, isCNumber]…], [annIds]]` | Residual MVars in a spec's node, expression and registry types, restricted to harvested keys; plus the free vars of its declared type |
| `["flex", r, m]` | Flex-construction mark: requester `r` marked ctor spec `m` |
| `["sr", settle, spec, wrote, sane, {…}]` | One per **target row** of a settle (see below) |
| `["cost", spec, c]` | Inliner `computeCost` of each live spec in the pruned mono graph (same SpecIds) |

Spec-line fields:

| Field | Meaning |
|---|---|
| `id` | SpecId |
| `m`, `n` | Home module and name (an accessor has `m = ""` and `n = .field`) |
| `k` | Node kind: `define` / `ctor` / `box` / `enum` / `link` / `cycle` / `port` / `manager` / `extern` / `accessor` |
| `gen` | The declared type has a type variable |
| `cr` | A creation demand was recorded |
| `wid` | The creation demand was budget-widened |
| `aS` | Rule R's test: a lambda set at an argument-side position |
| `cK` / `cKs` | Rule K / Ks canonical: 1 yes, 0 no, -1 generic |
| `live` | Present in the pruned final graph |
| `mrg` | The spec `mergeConvergedSpecs` merged it into, or -1 |
| `oR` / `oK` / `oKs` | The compiler's owner sets |
| `km` | Homes of the custom types in the creation key |
| `kmid` | Member ids in the creation key |
| `ck` / `kl` | `toComparableMonoType` of the creation key (first 300 chars) and its full length |
| `nk` | Semantic normalized key (see rule K), up to 20000 chars |
| `sz` | Expression nodes of the drained body (X7's measure) |
| `refs` | Specs referenced by the body |
| `cm` | Members on the head set of every call's callee type (the sites where AbiCloning looks up `specsByGlobal`) |
| `lh` | Members of the closures in the body |

**Settle rows.** For each settle (`vc` = `settleVarCtorRows`, `cr` = `settleCtorRows`, `vl` = `settleVarLambda`):
- **Target rows.**
  - `vc`: ctor rows (the global's own node is `Ctor`/`Box`) with an `LVar`.
  - `cr`: ctor rows with a ⊤.
  - `vl`: any row with an `LVar`.
- **Row fields.**
  - `wrote`: arrow positions the global settle changed on the row.
  - `sane`: the census's whole-program re-run equals what the real pass produced.
  - `{"R": [[owner, d8]…], "K": …}`: owners whose per-owner result differs from the global one. `d8` = `[narrower, wider, incomparable, ownerWrites, ownerLoses, otherDiff, topKind, shape]`, from the owner's side relative to global.
- **`vc` extras.** `GN` is the diff when ctor cells are keyed by GLOBAL instead of name (whole program). `GW` is the positions written under global keying. `GK` is the per-owner (K) result vs global-keyed.
- **`vl` extras.** `mids`: the row's members.

**How the re-runs work.** The re-runs call the **real** settle functions, which are passed in from the
driver. They run on a compact copy of the input state whose registry holds only the rows in scope,
plus the owner's nodes for `vl`. `flexCtorSpecs` is remapped. A per-owner result is therefore exactly
what the real pass computes over that owner's specs. That is first-order: everything else, such as
flex marks and member ids, is the global run's.

## The rules

**R (X7).** A spec is home-owned iff all of these hold:
- its global is a top-level `Mono.Global`;
- its declared type (annotation, else node type) has no type variable;
- its creation demand has no `LSet`/`LPartial` at an argument-side position of the arrow spine.

**K (key ownership), as implemented.** A spec is home-owned iff all of these hold:
- the global is a `Mono.Global` with no type variable in its declared type;
- its creation demand was not budget-widened;
- `normKey(creation key)` equals the normalized form of one of the global's **canonical seed keys**.

The canonical seed keys are what a demand that carries no caller information produces. Both are
computed post-drain on a throwaway copy of the drained state.

1. **Full path, nothing unified with a caller.**
   - `instantiateWithSignature g ann`, when g's LSS signature is memoized; otherwise a plain isolated
     load of `ann`. This applies only g's own signature facts, which are callee information that an
     interface can publish.
   - Then `zonkToMono`, then `stampSelfSpine g`.
2. **Ground fast path.** `stampSelfSpine g (canTypeToMono ann)`, with every non-spine arrow ⊤. This is
   what `translateGlobalCallFast` demands.
3. **Variants 1 and 2 read back through the store** (`monoTypeToVarS` then `zonkToMono`). This grounds
   the provisional `c|`/`g|` member that a stamp writes. A real call's head is usually injected before
   the read-back, so it carries the ground id.

**Normalized key.**
- Every `LTop` and every `LVar` is the one token `?`. An unconstrained arrow reads back as `LVar n` on
  the full path and as ⊤ on the fast path, and neither carries information.
- Members are named by what they stand for. Provisional, ground and qualified ids of one global are
  `g:<global>`. A partial application is `p:<global>/<k>`. Every instance of a source lambda is
  `l:<raw id>`. Kernels are `k:`; accessors `a:`.
- `LPartial` stays distinct (`+`).
- So K says: the key holds exactly the lambda-set information that g's own declaration and signature
  determine. Any extra member, wherever it sits, is caller-supplied.

**Ks (strict).** `Mono.eqKeySpec` with one of the four raw canonical variants.

**Kh (offline only, a diagnostic).** K, but a key that departs from the canonical key **only in its head
arrow's set** counts as canonical. Head sets get polluted when a reference flows into a collection
with its siblings, e.g. `[benchInt, benchString]`. The body cannot use that information.

**Owners.**
- A home-owned spec is owned by its home module.
- A spec that nobody enqueued (main, the flags decoder) is owned by its home.
- Every other spec takes the fixpoint union of the owners of its requesters. Requester `-1` means the
  main module. This is X7's propagation. Memo-hit edges count as edges.
- `analyze.py` recomputes owners from the raw edges and checks them against the compiler's (`check:`
  lines).

**Why these definitions.**
- A spec is owned by its home module only when the home module could produce its key by itself:
  "seed every non-generic global at its canonical key", with no knowledge of importers. That is what
  makes "home-owned" self-derivable and keeps every key module inside the home's closure.
- Anything else depends on what a requester passed in, so it goes to the requester.
- Normalizing ⊤ against `LVar`, and ground against provisional ids, removes engine artifacts that are
  not caller information. Ks shows how much that normalization matters: on benchmarks, only 3 specs
  differ from K.

**Caveats on K.**
- **Signature facts are trusted to be callee-only.** A signature whose `sources` edges
  (param → result flow) were resolved against a caller's arguments is caller information. It would
  show up as non-canonical, which is safe.
- **Raw ids are whole-program counters.** Raw source-lambda ids in `l:` names come from
  `AssignMVarIds`. That is fine within one run, but not stable across edits (03).
- **The canonical key is computed after the drain**, from the drained member table and signature
  memo. A global whose signature was never memoized uses the trivial-signature form.
- **Kinds without members are not stamped.** For port, manager, extern and cycle-handle globals, a spec
  counts as canonical when its creation demand has no set at all.

## Offline tables (`analyze.py`)

1. **Ownership** under R / K / Ks / Kh:
   - home vs requester-owned counts, multi-owner specs, orphans;
   - variant-A copies with spec, node and cost factors, and the maximum number of owners;
   - R-home specs that are K-requester (caller-shaped keys R misses);
   - non-generic globals with more than one home-owned spec;
   - K-requester non-generic keys classified by where they depart from the canonical key
     (`head`, `resultSpine`, `argSide`, `inData`, combinations), from parsing `nk`;
   - edge classes: to requester-owned, to home-owned in the same module, to home-owned in another
     module;
   - joins (codes 2/3) from a requester outside the callee's owners;
   - home-owned specs demanded only by other modules;
   - coverage of body references by the enqueue log.
2. **Validity.** For every (spec, owner) pair, each required module must be in the owner's reflexive
   transitive import closure.
   - The required modules are: the global's home, `km` type homes, the homes of the key's members, and
     the homes of the callees in `refs`.
   - A lambda member's home is the home of the specs whose bodies hold its closure (from `lh`). If
     there are none, it is any module whose node holds the source lambda.
   - **Import graph:**
     - local modules come from the details' `deps`, completed by parsing the project's
       `source-directories` (the details are empty on a cold build);
     - package modules come from parsing `<pkgdir>/src`;
     - default imports are added to every module;
     - TOpt use-graph edges outside the closure are reported, excluding `elm/kernel` pseudo-modules.
3. **Reachability.**
   - Every spec assigned to O must be reachable from O's own roots through specs assigned to O. O's
     roots are its home-owned specs, plus the program roots for the main module. This holds by
     construction of the union propagation, so it is a consistency check.
   - Separately: the number of home-owned roots whose key is **not** canonical. Such a root cannot be
     seeded by its home module alone. Under R these are exactly the caller-shaped "home" specs.
4. **Duplication.** For all specs and for live specs:
   - **Variant A:** Σ copies, counted in specs, expression nodes and inliner cost.
   - **A+C:** a requester-owned spec whose home and every key module are package modules counts once
     (the pool).
   - The top duplicated globals by extra cost.
5. **Settles.** Per settle and rule:
   - groups and groups spanning more than one owner (`vc` by ctor name, `cr` by ctor global, `vl` per
     row as in X7);
   - (row, owner) pairs, differing pairs, diff categories;
   - written rows and positions in owner-spanning groups (what option (b), the ⊤ fallback, loses);
   - ctor-name collisions;
   - `vc` keyed by global vs name;
   - **consumers** of every written row: the row spec, its body referrers, the specs whose call heads
     (`cm`) name a member of the row's global (AbiCloning's exact-match/pap target lookup over
     `specsByGlobal`), and the other specs of the same global (`mergeConvergedSpecs` siblings). This
     gives consumer counts, K-owner modules, and (row, consumer) pairs with a foreign owner. That is
     the blast radius of a link-time settle.
6. **Taint** under R and K:
   - harvested keys and keys harvested in more than one owner;
   - residual-MVar occurrences classified as X7 does (local / same owner / cross-owner,
     CNumber vs CEcoValue);
   - license flips caused by cross-owner taint;
   - flex marks from outside the marked spec's owners.

**`--per-spec`** writes one TSV row per spec keyed by `global` + a hash of the semantic `nk` key, with
the owners under every rule. Two dumps of the same program can be diffed this way, although SpecIds and
member ids move between runs. The self-compile is not deterministic run to run, so compare
aggregates, or diff the per-spec TSVs.

## Smoke tests (2026-12-06)

**Native.** `smoke-native.sh` compares variant `base` (unmodified), `x7b` with the census off and
`x7b` with it on. All runs were cold.

| Input | MLIR (base == off == on) | Wall time, census off → on |
|---|---|---|
| benchmarks | byte-identical | 3.4 s → 3.7 s (RSS 687 → 746 MB) |
| X7 counterexample | byte-identical | — |
| x7b-keyowner | byte-identical | — |

The Stage-1 JS compiler gives the same (benchmarks: 15 s → 16–18 s).

**Benchmarks, native, cold** (`/tmp/x7k/instr-runs/native-bench.report.txt`):

| | R | K | Kh |
|---|---|---|---|
| specs: home / requester-owned | 1076 / 5059 | 883 / 5252 | 1073 / 5062 |
| multi-owner specs | 652 | 766 | 652 |
| variant A, specs / nodes / cost | ×1.35 / ×1.22 / ×1.21 | ×1.27 / ×1.19 / ×1.18 | ×1.35 / ×1.23 / ×1.22 |
| variant A+C, cost | ×1.0014 | ×1.0012 | ×1.0014 |
| invalid (spec, owner) pairs | **191** (all home-owned, a member of an importer in the key) | **0** | 187 |

- **K's departures from the canonical key:** 190 `head`, 186 `argSide+inData`, 43 `argSide`, 4 `resultSpine`.
- **Kh is invalid.** Head-set pollution also drags importers' members into the key, so a head-blind
  rule would need the head to be re-canonicalized at demand time.
- **Settles:**
  - `vc`: 19 target rows, 1 written, in an owner-spanning group.
  - `cr`: 6 target rows, 2 written (6 positions), both lost per owner under R and K.
  - `vl`: 130 targets, 0 written.
  - All compact re-runs match the real settles.

**X7 counterexample under K.** `X7.Lib.Op` at its canonical key is now K-home-owned by `X7.Lib`. Its
`LVar` argument row is written globally. Lib's per-owner `varCtorRows` result is narrower, and keying
cells by ctor global does not change that. X7's miscompile class therefore persists under key
ownership. The importer-constructed `Op@{l}` rows are requester-owned by the importer.

## What was ported from X7, and what was not

**Ported:**
- the enqueue log (now deduplicated, with hit codes and budget widening);
- call-memo hit edges;
- creation demands, seeds and roots;
- the harvest twin, kernel-license reads (plus the kernel-alias check X7 did not instrument) and flex
  marks;
- owners R (plus K, Ks), the three settle comparisons (now with the real settle code), the varCtor
  name-collision count, and taint residual classification.

**Not ported** (X7 found them owner-scope-sound or numbering-only; their hook sites changed
substantially):
- `rootLamOf` reads and inserts, μ-tie events, `demandQualified` candidates;
- LSS-signature hit/inference attribution;
- the per-owner LSS shared-key join comparison. Joins from a foreign owner are still counted, from the
  hit codes.

X7's `hasNumberVar` read hook no longer has a site: `Translate.hasNumberVar` is gone, and taint is now
read at zonk (`Store.residualWithTaintC`). That is covered post hoc by the `mv` residual census, as in X7.

## Known caveats

- **SpecIds.** The census uses the drained state's SpecIds. `mergeConvergedSpecs` later merges
  converged specs (`mrg`; 284 of 6135 on benchmarks), and prune drops unreachable ones (`live`). The
  duplication table reports all specs and live specs separately.
- **Consumers are a mono-time proxy.** AbiCloning runs after inlining, on the post-mono graph. The call
  heads it sees differ from those in the drained bodies.
- **Cost is not post-GlobalOpt.** It is inliner `computeCost` on the pruned mono graph, before
  inlining, unlike X2's post-GlobalOpt measure.
- **First-order comparison.** Settle re-runs and taint classification compare against the real global
  state. Per-owner knock-on effects (different demands or member ids in a per-owner run) are not
  simulated.
- **Cost of the census.**
  - Small on benchmarks (+10 %).
  - On the self-compile, the per-owner settle re-runs (2 rules × about 340 owners, plus the varCtor
    by-global partitions) and the canonical-key computation are the main extra cost. They are not
    measured yet.
  - The dump will be tens of MB: `nk` for every spec, up to 20000 chars each.
- **Contaminated bootstrap build.** I edited `/tmp/x7k/repo/compiler/src` in place while the bootstrap
  of that tree was running (edits from about 09:40, bootstrap from 09:32). Its `build/` Stage 1 to 7b
  artifacts may therefore contain some of the instrumentation, which is inert when off.
  `/tmp/x7k/variants/base` was built from an unmodified copy and is clean.
- **Shared `~/.eco`.** My first Stage-1 JS smoke runs used the default `~/.eco`, before I knew about
  `ECO_HOME`. The benchmarks run passed `--local-package eco/system=/tmp/x7k/repo/system-kernel-cpp`,
  which may have re-registered eco/system there. The native runs used `/tmp/x7k/eco-home`.
