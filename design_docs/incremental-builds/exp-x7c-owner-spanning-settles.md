# X7c: Settles over rows that span owners

**Status:** run on 2026-12-06 against master `7d2b5e8`, in the bootstrapped copy used for X7b
(`/tmp/x7k/repo`). The patch is `experiments/x7c-settle-ablation.diff`. It is X7b's census plus a
settle-mode switch, and applies to master. Scripts, the edit generator and the raw result tables
are in `experiments/x7c/`; the scripts still carry their `/tmp/x7k` paths. Everything is env-gated:
- `ECO_EXP_SETTLE=global|spanTop|off`, where `global` is the default and is today's path;
- `ECO_INC_OWNER_CENSUS=<path>`.

With the patch applied and both variables unset, output is byte-identical to the unpatched
compiler on both programs.

**Question.** X7b showed that rule K does not fix the post-drain settles:
- `settleCtorRows` writes 442 rows (1,572 positions);
- 433 of those rows lie in groups whose specs span more than one rule-K owner;
- a per-owner settle is narrower in 1,462 positions, which is the false-singleton direction.

It left two designs and three measurements open (04 §5):
- **option (b):** leave owner-spanning rows at ⊤;
- **option (a):** a link-time union of per-owner partial rows, with early cutoff.

X7c measures:
1. the **precise consumers** of settled rows: which functions' final MLIR actually changes when the
   settles are restricted or removed;
2. the **cost of option (b)**;
3. the **churn** of settled rows, and of their partial and union values, over an edit set. This is
   what option (a)'s early cutoff would have to absorb.

## Verdict

- **Adopt option (b) in the incremental profile.** It costs nothing measurable.
  - **Settle per owner** when a row's group lies inside one owner.
  - **Leave the row at ⊤** when its group spans owners.
  - **On the self-compile,** (b) gates 433 `cr`, 3 `vc` and 4 `vl` rows, and the MLIR stays
    identical to the whole-program settle, up to spec-id numbering. That means 0 of 57,105
    functions differ, at both comparison levels.
  - **On the benchmark app,** (b) adds one 4-line duplicate function (`Maybe.Nothing` at a second
    key). No function's code changes.
  - Identical MLIR means identical code, so the runtime cost is 0 on the self-compile.
- **The settles barely reach codegen at all.** Switching all three settles off changes no function
  on either program.
  - It only *adds* functions: 4 duplicate spec instances on the self-compile and 1 on the bench.
  - A ⊤ row gives some specs a second key, and the duplicate has the same code.
  - The 9,668 "consumers in 253 modules" from X7b are an over-approximation of a dependency that,
    at the final MLIR, is empty today.
- **Option (a) would buy nothing and churns where it matters.**
  - **Ordinary edits** (e1-e10, X1's set ported to master) change **0** settled rows, 0 union
    values and 0 per-owner partials.
  - **Edits aimed at the settles** (e11-e14) change 4-129 settled rows in 1-5 groups.
    - In every such group the union changed as well. Early cutoff at the union never fires (0 of
      9 groups).
    - Early cutoff at the consumer's MLIR always fires: **0 settle-induced dirty functions** in
      all 14 edits.
  - So (a) would rerun a link step and remonomorphize consumers on exactly the edits where (b)
    reruns nothing, only to find no output change.
- **Soundness of (b) is by construction.** ⊤ is the settles' pre-heal value, and the drain runs on
  it already: `settleCtorRows` only enriches rows that carry ⊤. No owner ever sees a narrowed row
  it did not compute in full, so the false-singleton class cannot arise.

## Method

**Settle modes** (`Monomorphize.monomorphizeExp`):

| Mode | What it does |
|---|---|
| `global` | Today's path: `settleVarCtorRows` (`vc`), `settleVarSuccessors`, `settleCtorRows` (`cr`), `settleVarLambda` (`vl`) over the whole registry |
| `spanTop` | Option (b). Each settle runs as today, then every registry row that it rewrote and whose group spans more than one rule-K owner is restored to its drained value (⊤ for `cr`). Owners come from the census's rule K (X7b). The group is the ctor name for `vc`, the ctor global for `cr`, and for `vl` the union of owners of the specs whose bodies hold the lambda's closures. |
| `off` | No `vc`/`cr`/`vl` writes at all (`settleVarSuccessors` still runs). An upper bound on what the settles contribute. |

**Gate check** (`x7c/gatecheck.py`, report `x7c/gatecheck.report.txt`). With the census dumped
in `spanTop` mode, every row that the whole-program run writes but the gated pass did not keep was
counted. On the self-compile:
- **`cr`:** all 433 owner-spanning written rows were gated, and the 9 single-owner rows were
  written as in `global`;
- **`vc`:** 3 of 3 rows were gated;
- **`vl`:** 4 rows were gated and 3 matched.

These are exactly X7b's owner-spanning counts, so the gate does what option (b) specifies.

**MLIR comparison** (`x7c/mlir_funcs.py`).
- *Items:* every top-level MLIR op is one item, grouped by its symbol with digit runs normalized.
- *Level 1:* an item's own text, with symbol references normalized.
- *Level 2:* level 1 plus the level-1 hash of each direct callee, so a caller whose callee changed
  also counts as changed.
- *Noise:* two `global` self-compiles differ by 0 items at both levels. This is the base-vs-base
  noise floor.

**Programs:**
- the self-compile, cold, about 1 min and 7.1-7.9 GB RSS per run;
- the benchmark app from X7b, about 3 s.

**Edits** (`x7c/make_edits.py`, applied to a pristine copy of the compiler source):

| Edit | Change | Kind |
|---|---|---|
| e1 | string literal in the leaf CAF `Terminal.Main.outro` | X1 |
| e2 | new case branch in `Intrinsics.stringIntrinsic` | X1 |
| e3 | new `Dict String <new type>` CAF plus a `Dict.get` at that type | X1, new specs |
| e4 | new field in record alias `Ctx.FuncSignature` (every construction site) | X1, type change |
| e5 | parameter rename | X1, no-op |
| e6 | unused top-level function with a lambda in `Compiler.Core.Name` | X1, new lambda |
| e7 | crash message in `Prelude.head` | X1 |
| e8 | new top-level function in `Builder.Eco.Config`, one call site | X1 |
| e9 | comment only | X1, no-op |
| e10 | extra `String.replace` in the widely used `Names.canonicalToMLIRName` | X1 |
| e11 | an importer (`Compiler.Docs`) constructs the function-carrying `RResult` (home `Compiler.Reporting.Result`) with a **new lambda** | settle stress: adds an inhabitant |
| e12 | remove one such construction (`Pattern.verifyWithIds`) | settle stress: removes an inhabitant |
| e13 | a new lambda inside a polymorphic container (`Maybe`, elm/core), built in `Terminal.Make`, destructured in `Maybe`, folded in `Builder.Eco.Config` | settle stress: package-owned ctor |
| e14 | an importer passes a new error-building lambda into the function field of `Compiler.Lexer.Primitives.Eerr`/`Cerr`, the most-settled ctor rows | settle stress: widest group |

Each edit was compiled twice, in `global` (with the census) and in `off` mode. "Settle-induced
dirty" means a function that is dirty against base in `global` but not in `off`: it changed only
because a settled row did.

## Results

### 1. Precise consumers (ablation, self-compile and bench)

| Comparison | Self-compile: functions changed (L1 / L2) | Bench app |
|---|---|---|
| `global` vs `global` (noise) | 0 / 0 | n/a |
| `global` vs `spanTop` (option (b)) | **0 / 0** | 0 changed, **1 added** (`Maybe_Nothing`, 4 lines) |
| `global` vs `off` | 0 changed, **4 added** (`Type.toAnnotation` at a second key, 3 `Terminal.Main` lambdas) | 0 changed, 1 added (same `Maybe_Nothing`) |

The added functions are in `x7c/added-functions.mlir.txt`. Each is a second instance of an
existing spec, at a key that now holds ⊤ where `global` had a settled set, and its code is the
same. No function in either program changes its *code* because of a settle.

**Interpretation.** This is a reading of the data, not traced through the code:
- a constructor's own spec just builds the value, whatever its row says about a function field;
- the code that later calls the stored closure is specialized by its *own* types, which the
  settled row does not narrow;
- so the settled row only decides whether two constructor keys coincide.

The miscompile the settles guard against needs a *partial* union that looks singleton. ⊤ is the
opposite of that.

### 2. Cost of option (b)

- **Self-compile:** identical MLIR, so identical object code and 0 runtime cost. Mono wall time
  was 1:01.7 (`global`) against 1:05.4 (`spanTop`, census machinery switched on for the owners).
  The gate as built costs the census, not the ⊤; a real implementation knows owners directly.
- **Bench:** one extra trivial function, so 0 measurable runtime cost.
- **Not run:** timing an eco built with `spanTop` against one built with `global` (step 2b in
  `x7c/step2_eco.sh`). It is redundant, because the two builds emit the same MLIR.

### 3. Churn over edits (self-compile)

`x7c/step3-table.tsv`, base = pristine source. `base2` is a second compile of the base (noise).

| Edit | rows ± | rows whose settled result changed | groups whose union changed | groups with a changed partial (union same) | owners with a changed partial | dirty functions (global) | **settle-induced** |
|---|---|---|---|---|---|---|---|
| base2 | 0 | 0 | 0 | 0 (0) | 0 | 0 | 0 |
| e1 | 0 | 0 | 0 | 0 (0) | 0 | 2 | **0** |
| e2 | 0 | 0 | 0 | 0 (0) | 0 | 4 | **0** |
| e3 | 0 | 0 | 0 | 0 (0) | 0 | 18 | **0** |
| e4 | 33/33 | 0 | 0 | 0 (0) | 0 | 36 | **0** |
| e5 | 0 | 0 | 0 | 0 (0) | 0 | 0 | **0** |
| e6 | 4/4 | 0 | 0 | 0 (0) | 0 | 0 | **0** |
| e7 | 0 | 0 | 0 | 0 (0) | 0 | 12 | **0** |
| e8 | 4/4 | 0 | 0 | 0 (0) | 0 | 3 | **0** |
| e9 | 0 | 0 | 0 | 0 (0) | 0 | 0 | **0** |
| e10 | 0 | 0 | 0 | 0 (0) | 0 | 2 | **0** |
| e11 | 4/4 | 4 | 1 | 1 (0) | 1 | 3 | **0** |
| e12 | 0 | 4 | 1 | 1 (0) | 1 | 90 | **0** |
| e13 | 8/24 | 4 | 5 | 5 (0) | 1 | 6 | **0** |
| e14 | 0 | 129 | 2 | 2 (0) | 4 | 37 | **0** |

- **Rows ± with no result change** (e4, e6, e8) are rows whose key changed: the same row was
  re-keyed, with the same settled content. Under structured lambda ids (03 §5) these would not
  appear.
- **e11-e14** move settled content as designed:
  - every group whose partial changed also changed its union;
  - e14 rewrites 129 rows across 2 groups and 4 owners.

  Even so, nothing in the MLIR changes because of it.
- **Dirty functions** are the edit's own footprint and are the same in `off` mode. The settles
  add nothing to any edit's blast radius.

## Recommendation for 04 §5

1. **Incremental profile: option (b).**
   - Run each settle per owner over the rows whose group is owner-local.
   - Leave owner-spanning rows at ⊤.
   - No link-time settle and no published partial rows.
2. **Define a row's group by constructor global, not name** (X7b fix 4). That keeps `vc` groups
   from spanning owners by name collision.
3. **Keep a guard.** The result rests on two programs. Add a check to the incremental profile's
   test lane: `ECO_EXP_SETTLE=spanTop` vs `global` must produce no *changed* function on the E2E
   suite, only added duplicates.
   - If a changed function ever appears, it identifies a real consumer.
   - That consumer can then be scoped (for example, publishing only that row in the owner's
     interface) without adopting option (a) wholesale.
4. **Clean builds may keep `global`.** It is equivalent in output, and the duplicates it avoids
   are few.
5. **Side finding, not acted on:** with all three settles off, both programs change no function.
   Whether the settles still earn their keep is a question for the LSS owners, not this design.

## Limitations

- **Two programs.** The self-compile is closure-heavy in data (`RResult`, `Eerr`/`Cerr`), which
  is the pattern the settles exist for, but E2E programs were not run.
- **Name-normalized comparison.**
  - Symbols are compared with digit runs replaced. Two calls to *different* specs of one function
    would match at level 1, but level 2 catches a callee whose text differs.
  - Same-size output and same item counts support "renumbering only".
- **First-order `spanTop`.** The gate restores rows after a global settle. A real per-owner solver
  would settle owner-local rows from its own partial view. For single-owner rows that partial is
  the complete union, so the result is the same.
- **`off` and `spanTop` were not compiled per edit** for the bench app, and `spanTop` was not
  compiled per edit for the self-compile. Per-edit settle-induced dirtiness was measured as
  `global` minus `off`, which bounds `spanTop`.
- **The X7c agent stalled** after its runs finished, waiting on a table that no step produced.
  The comparisons for e4-e14, the churn table and the gate check were finished from its scripts by
  hand on 2026-12-08. The raw run outputs are unchanged.
