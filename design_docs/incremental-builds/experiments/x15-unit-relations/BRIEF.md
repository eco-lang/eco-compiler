# Brief: every relation between two compilation units in Eco

Eco is a whole-program Elm compiler written in Elm (`/work/compiler/src`) with a C++ back end (`/work/runtime/src/codegen`).
We are NOT designing an incremental engine now. We want the complete list of ways in which the compiled output (or the build work) of
one unit X can depend on something in another unit Y, including "spooky action at a distance": X changes although X does not
call, and perhaps does not even import, Y.

The user's own words: *"There are more dependencies between units than simply one calling a function in another. We have numbered constants
bumping the number index causing other unrelated ones to change their index. We also have issue with changing the shape of a type impacting other
modules that do not directly consume the shape, but do consume the type; possibly those could still work with the changed shape since they
only pass around references. ... explore all the relations that can exist between 2 compilation units and list them all. Then explore the ways in which
changes to those relationships can trigger recompilation if one end changes. Then ask, is that always necessary, or is there some way the relationship can
be made stable, for example by not using global indexes for names."*

"Unit" = Elm module, at three levels of work: M (module compiled again from source), S (spec translated again; a spec is one global at one type), U (output unit
generated again: an MLIR fragment, usually one module's specs), and B (back-end work: a function/object lowered again).

## For every relation, answer

1. **Fact and reader.** Which fact about Y, read by what in X, at which file:line of the CURRENT source.
2. **Path.** How X and Y are connected: X references Y directly / through n others / X is referenced by Y (against import order) / they share a type / they share
   a member of a lambda set / share a constructor name, content, hash bucket, ... / nothing but being in one program.
3. **Trigger.** The smallest edit in Y that fires it, and what happens to X: M, S, U, B, or only "a decision is solved again".
4. **Kind.** ESSENTIAL (X's correct code really differs, whatever the compiler) / OPTIMISATION (X's code differs because of a whole-program optimisation: necessary given that
   optimisation) / REPRESENTATION (a data-layout or calling-convention choice shared by both sides) / ARTIFICIAL (names, numbers, order, hashes over too much, too coarse a granularity,
   a tie-break, a check: X's code need not differ or X need not be redone).
5. **Can it be made stable, and how?** e.g. content or owner-based names instead of indexes; symbolic reference resolved at link time instead of a copied value; reading a narrower fact (early cut-off);
   deciding from one side alone (contract); hysteresis or pinning a decision (note: then output may depend on history; the user wants warm output == clean output, so say if an idea breaks that);
   indirection; finer units. Give what it costs (run-time speed, code size, complexity, risk), and if you do not know, say so. "Cannot be made stable" is a valid answer.
6. **Evidence mark.** PROVED (you built it and saw it) / READ (file:line) / SUSPECTED.

Also list relations you looked for and that do NOT exist any more or are off by default (one line each), so nobody hunts for them again.

## Start from, but do not trust

- `/work/design_docs/incremental-builds/08-dependency-relation.md` section 5: a catalogue of ~120 relations of 2026-10-06, ids F-*, G-*, B-*. It is OLD: paths were renamed, stable names landed, passes were replaced.
  Every row in your segment must be accounted for: still there / gone / changed. Use its ids for the mapping.
- `/work/design_docs/incremental-builds/experiments/x14-forward-delta/reports/passes.md` (section 3: channels N1 to N13), `review-sound.md`, `trace.md`: from today, reliable, not complete.
- `/work/design_docs/incremental-builds/03-identity-and-stability.md`, `09-residual-relation-by-phase.md`: ideas for cures.
- `/work/design_docs/invariants.csv`: grep it for ids and terms of your segment (NAME_001, CGEN_114 to CGEN_120, BUILD_*, CANON_007, MONO_*, LSS_*).

## Completeness is the point

Go through the source of your segment pass by pass. For each function that takes something about the whole program (a registry, an array of nodes, a Dict built by a fold over
all specs, a run-wide counter, a table, a context), ask: what of ANOTHER unit does it read, and where does the result go? Say in the report which files you read in full,
which in part, and which not. Look in particular for: counters and first-seen orders; elections and ties; thresholds and budgets; uniqueness and consensus; keys that are coarser than the thing they stand
for (bare names, type constructor instead of instance, whole table hashed); facts passed on by a middle module; absence facts ("no other X exists").

## Tools

- `/tmp/rel/h.py CASES.py OUTDIR [case...]`: builds small multi-module programs (base, warm edit, clean edit) and prints which modules were compiled, specs translated, slices changed with the
  component, and units generated WITH THEIR DISTANCE to the edited module. Read its docstring; examples of cases: `/tmp/ic/review-sound/cases_def.py`. One case takes about 2 s. Write your own
  cases file in your folder and prove your surprising relations with it: at least the ones with no direct reference. First check that the base really compiles.
- `/tmp/ic/bin/eco-cur` with `/tmp/ic/bin/README` (needs a private ECO_HOME; h.py makes one). A slice's components c1 to c5b are explained at the top of `Compiler/GenerateMlir/Slices.elm`.
- Settings: `Compiler/Config.elm`. Optimized mode is the default subject; note where development mode differs.

## Rules

- `/work` and `/tmp/ic` are READ-ONLY. Write only in your folder `/tmp/rel/<track>/`. Never commit. No `rm -rf`, no rm with globs: move things aside.
- No self-compiles of the compiler and no builds of the C++ tree: small programs only. (The machine is shared by five agents.) Every command needs a time limit (`timeout 100 ...`), and grep needs a file or folder argument.
- Do not start other agents.
- Write `/tmp/rel/<track>/REPORT.md` as you go, so that nothing is lost. Structure: 1. the most important findings (at most 10 lines); 2. the table of relations, with ids of your own prefix, one row each:
  `| id | relation (X <= Y) | path | trigger edit -> what is redone | kind | stabiliser and its cost | mark, file:line | old id |`; 3. a short section for each relation that is surprising, or whose
  stabiliser needs explanation, with the smallest example; 4. gone or off by default; 5. account of the old catalogue rows; 6. coverage: files read in full/part/not; 7. what you are unsure of.
- Plain, precise English. Say what you verified and what you did not. Do not inflate: two rows that are one mechanism are one row.
- Your final message: under 500 words, the main findings and the path of the report.

(Added later: `h.py` now also says for each generated unit whether its fragment is byte-IDENTICAL to the base's or differs, and lists all fragments that differ. An identical fragment = the regeneration was not needed.)
