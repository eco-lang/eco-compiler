# X7b: Ownership by spec key

**Status:** run on 2026-12-06 against master `7d2b5e8`, in a bootstrapped copy of the tree
(`/tmp/x7k/repo`). The instrumentation is `experiments/x7b-owner-census.diff`; the analysis, run
scripts, extra input and raw reports are in `experiments/x7b/`. None of it is applied to the
repository's source; the census is env-gated (`ECO_INC_OWNER_CENSUS=<path>`) and off by default.

**Question:** X7 (`exp-x7-owner-scoped-mono-soundness.md`) found requester-scoped monomorphization
unsound as proposed and recommended "ownership by spec *key*, not by definition" (its step 1), plus
a fix for the post-drain settles (step 2). Neither was measured. X7b measures:
1. rule K, ownership by key, against X7's rule R;
2. whether each (spec, owner) pair fits a compilation unit: everything the spec's key and body
   need lies in the owner's transitive import closure;
3. whether every spec assigned to an owner is discoverable from that owner's own roots;
4. the duplication of per-requester copies under K;
5. the settles under K, and who consumes a settled row;
6. number-taint reads across owners under K.

## Verdict

- **Rule K is a valid placement rule.** On both programs: 0 invalid (spec, owner) pairs, 0
  home-owned specs whose key is not self-derivable, 0 specs unreachable from their owner's roots.
  Rule R has 4 (self-compile) and 191 (benchmarks) invalid pairs, all caller-shaped keys it wrongly
  leaves with the definition's module.
- **X7 overstated the caller-shaped problem.** X7 read "2,379 home-owned specs demanded only by
  other modules" as caller-shaped keys. Almost all of those are canonical specs called from an
  importer, which is an ordinary callee → caller dependency in import order. Only **65** of R's
  home-owned specs on the self-compile (194 on benchmarks) have a key that differs from the home's
  canonical key.
- **Two prerequisites for K that master does not meet.**
  - *A unique canonical key per global.* 442 non-generic globals have two home-owned specs, and
    in 438 both are live.
    - **408:** the raw keys differ only in the head member. One holds the constructor member
      (`c`), the other the ground-global member (`G`) for the same global.
    - **25:** equal after normalization, but differing past the first 300 characters of the
      recorded raw key, so not classified.
    - **9:** the solver's two demand paths produce genuinely different canonical keys. The full
      path applies the global's own LSS signature; the fast path does not.

    The member table also shows 8,593 globals with more than one global-kind member id. The
    design fix is in 02 §2.2 (P1).
  - *Stable lambda ids in keys.* Requester-owned keys name raw source lambda ids (`l:12173`), which
    are whole-program counters (X7 step 5, doc 03).
- **K does not fix the settles: the settle numbers are identical under R and K.** The problem is
  not where a spec is placed but that a home-owned row's *inhabitants* are constructed by importers.
  In X7's counterexample the three caller-shaped `X7.Lib.Op` specs correctly move to the importer
  under K, but `X7.Lib`'s canonical `Op` row, which `run` dispatches on, is still narrower per owner
  than globally.
- **The settle problem is essentially `settleCtorRows` alone** (1,572 of the 1,588 positions written
  on the self-compile). Its consumers are spread over 253 modules (an over-approximation, see
  limitations), so a link-time settle (X7 option a) is not narrow unless settled rows get early
  cutoff.

## Method

- **Inputs:**
  - the compiler's own source: 459 modules with imports, 53,145 specs;
  - `examples/benchmarks`: 86 local modules, 6,135 specs;
  - X7's two-module counterexample;
  - a new three-module input, `x7b/inputs/x7b-keyowner`, with non-generic functions that receive
    callers' lambdas and functions that return their own.
- **Dump and analysis.** The compiler side only dumps raw facts (`x7b/INSTRUMENTATION.md` gives the
  format). `analyze.py` recomputes all owner sets offline; on every input they match the compiler's
  on all specs.
- **Settle re-runs.** These call the real settle functions on compact per-owner copies of the
  input state, once globally and once per owner. The global re-run matched the real pass on every
  row.
- **Import closure.** Built from the details' imports, with local modules parsed from source on
  cold builds. A spec's needs are:
  - the homes of the custom types in its key;
  - the homes of the members (globals, partial applications, source lambdas) in its key;
  - every spec its body references.
- **Output unchanged.** With the census on, the self-compile MLIR was byte-identical to the
  unmodified compiler's (14,297,990 bytes), as were the other inputs.
- **Cost:** +11 s (63 → 74 s) and +0.55 GB peak on the self-compile; 5 s for the analysis.

### Rule K

A spec is home-owned iff all three hold:
- its global's declared type has no type variable;
- its creation demand was not budget-widened;
- its normalized creation key equals the normalized form of one of the global's **canonical seed
  keys**.

The canonical seed keys are the keys a demand with no caller information produces, in the two
forms the solver uses:
- **full path:** `instantiateWithSignature` with only the global's own LSS signature, then
  `zonkToMono` and `stampSelfSpine`;
- **fast path:** `stampSelfSpine (canTypeToMono ann)`, as `translateGlobalCallFast` demands it.

Both are re-read through the store, so provisional members become ground.

Normalization:
- `LTop` and `LVar` become one "unknown" token;
- members are named by what they denote: `g:<global>`, `p:<global>/k`, `l:<raw lambda id>`.

Everything else is requester-owned. Its owner set is X7's fixpoint union over enqueue edges,
including call-memo hits.

**Variants.**
- **Ks** compares un-normalized keys.
- **Kh** also treats a key that differs only in its head set as canonical. Kh is **not valid**: a
  reference that flows into a list with its siblings carries the importers' members into its head
  set (`Char.isLower` keyed `F[isAlphaNum isLower]`), giving 187 invalid pairs on benchmarks.

## Results

### 1. Ownership

| | self R | self K | bench R | bench K |
|---|---:|---:|---:|---:|
| home-owned / requester-owned | 9,255 / 43,890 | 9,192 / 43,953 | 1,076 / 5,059 | 883 / 5,252 |
| R-home but K-requester (caller-shaped keys R misses) | — | 65 | — | 194 |
| K-home but R-requester | — | 2 | — | 1 |
| home-owned specs demanded only by other modules | 2,566 | 2,534 | 293 | 340 |
| specs with more than one owner | 4,884 (9.2 %) | 4,919 (9.3 %) | 652 | 766 |
| most owners for one spec | 147 | 147 (`Basics.append`) | 62 | 46 |
| distinct enqueue edges crossing owners | 17.4 % | 17.4 % | 12.4 % | 15.3 % |
| budget-widened creation demands | 0 | 0 | 0 | 0 |

**Where requester-owned non-generic keys depart from canonical** (self-compile, K; 590 specs):

| Where | Count |
|---|---:|
| argument-side lambda set | 333 |
| key too long to classify (> 20k chars) | 107 |
| lambda set inside data | 58 |
| result spine | 35 |
| argument side + inside data | 26 |
| head set | 25 |
| other combinations | 6 |

**Examples:**
- `Leijen.updateStyle` is called with a specific lambda.
- `Char.isLower` flows into a list next to `isAlphaNum`.
- `TypeVars.FlexSuper`'s result arrow carries a sibling constructor.

### 2. Owner validity

| | self R | self K | bench R | bench K | bench Kh |
|---|---:|---:|---:|---:|---:|
| (spec, owner) pairs | 69,270 | 69,320 | 8,260 | 7,806 | 8,276 |
| invalid | 4 | **0** | 191 (2.3 %) | **0** | 187 |

- **Every invalid pair under R is the same kind:** a home-owned spec whose key names a member from
  a module that the home does not import. Examples:
  - `GLSL.Syntax.PostInc` keyed with `Flip.flip`;
  - `SeqDictOps.bench*` keyed with `SeqDictKeys` lambdas.
- **One edge of the pre-mono use graph lies outside the import closure:**
  `obiloud/numeric-decimal:Numeric.Decimal` → `elm/parser:Parser.Advanced`. It is probably an
  import-parsing artifact and was not chased.

### 3. Per-owner discovery

Under K, every spec assigned to an owner is reachable from that owner's own roots, and every
home-owned root's key is self-derivable. This holds on both programs and both other inputs. Under
R, 65 (self) and 194 (bench) home-owned roots are not self-derivable.

This is a first-order check on the global run's edges. It does not simulate a per-owner solver
run.

### 4. Duplication under K

| | self | bench |
|---|---:|---:|
| A: per-requester copies (specs / nodes / cost) | ×1.30 / ×1.18 / ×1.17 | ×1.27 / ×1.19 / ×1.18 |
| A+C: plus a package pool (specs / nodes / cost) | ×1.20 / ×1.11 / ×1.105 | ×1.006 / ×1.001 / ×1.001 |

The most duplicated by extra cost are `Dict.balance`, `List.foldrHelper`, `List.foldl`,
`Dict.insertHelp` and `List.reverse`. This agrees with X2 (A 119.5 %, A+C 113.3 % of cost).

### 5. Settles

The self-compile results are below. The R and K numbers are identical in every column except the
group count (`vc` 324 vs 325, `cr` 243 vs 246).

| Settle | rows written (positions) | written rows in owner-spanning groups | per-owner result vs global | consumers of written rows |
|---|---|---|---|---|
| `settleVarCtorRows` (`vc`) | 3 (6) | 3/3 | 3 rows differ, narrower in 4 positions | 1,282 specs in 4 modules |
| `settleCtorRows` (`cr`, ⊤-heal) | 442 (1,572) | 433/442 | 433 rows differ; 1,539 positions, **1,462 narrower** | 9,668 specs in **253** modules |
| `settleVarLambda` (`vl`) | 7 (10) | 4/7 | 2 rows: owner misses a write | 443 specs in 17 modules |

- **Narrower is the unsound direction.** The owner sees fewer inhabitants than exist: X7's
  false-singleton class.
- **Keying `vc` cells by constructor global instead of name changes 2 rows** on the self-compile.
  203 constructor names are shared by distinct constructors (5,695 rows), so today's name keying
  really does couple unrelated modules.
- **Benchmarks:** `cr` writes 2 rows (6 positions), both in owner-spanning groups, and the
  per-owner result is narrower in all 6. `vc` writes 1 row.

### 6. Number taint

On the self-compile, 23 harvested keys are harvested in more than one owner. 5 specs carry
cross-owner taint, with **0** kernel-licence flips. No flex-construction mark comes from outside the
marked spec's owners. This agrees with X7: scoping `superTable` per owner is safe, at the cost of
small output differences.

## What it would take to make requester-scoped mono sound

1. **Adopt rule K for placement.** It is valid on everything measured.
2. **Make the canonical key unique per global** (designed in 02 §2.2 P1).
   - Intern one member per global, so constructor, provisional and value references all get the
     same member. That also removes today's ~430 duplicate live specs, mostly constructors: worth
     doing on its own.
   - Define canon(G) once, as the full path, and make the fast path agree.
   - Keep ⊤ and `LVar` distinct in real keys, because `settleVarLambda` writes only into `LVar`
     rows.
3. **Make source lambda ids structured** (designed in 03 §5).
   - A stabilizing pass at the end of PreMono assigns each lambda `(holder, origin, ordinal)`.
   - The same pass alpha-renames residual variables in keys.
   - Escaping lambdas' ids are published in the interface.
4. **Key varCtor cells by constructor global.** It is cheap and removes a real coupling (2 rows).
5. **Settles: K does not help, so choose explicitly.**
   - *Option (b), owner-spanning rows as ⊤.* It gives up `settleCtorRows` almost entirely (433 of
     442 rows). It is sound by construction; its runtime cost is the devirtualization lost on
     closures stored in data, which X3-style timing should measure.
   - *Option (a), a link-time settle.* It is only viable with **early cutoff on settled rows**:
     - each owner publishes the partial rows it constructs;
     - the link step unions them;
     - only consumers of rows whose union changed are re-lowered.
   - The next measurement is the *churn* of settled rows across an edit set like X1's, plus the
     *precise* consumers: the specs whose post-GlobalOpt code reads a settled row, which is
     narrower than the over-approximation here.
6. **Taint:** scope it per owner (0 licence flips).

## Limitations

- **The settle comparisons are first-order.** Each per-owner re-run uses the global run's input
  state; knock-on effects of a real per-owner solver run are not simulated.
- **Consumers are an over-approximation:** the row's spec, its referrers, specs whose call heads name
  its global, and same-global siblings, all taken from drained mono bodies. AbiCloning works on the
  post-inline graph.
- **Cost is the inliner's measure on the pruned mono graph**, before GlobalOpt.
- **107 keys exceed 20k characters** and are not classified by departure. The K decision itself is
  made in the compiler on full keys, and the offline recomputation matches it.
- **The bootstrap build may have seen partly edited sources.** The instrumentation was edited into
  the tree while the bootstrap ran. The comparison baseline `base` was built from an unmodified copy
  and produced byte-identical output.
- **Run-to-run determinism.** The bootstrap noticed that self-compile MLIR is not always identical
  between two runs on master: fresh-name counters shift by one or two. It did not happen in these
  runs, but Stage 8c's byte-equality gate may be exposed to it.
