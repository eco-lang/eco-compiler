# Brief: explain the spooky relations, and find and TRY a cure for each

Eco is a whole-program Elm compiler written in Elm (`/work/compiler/src`), with a C++ back end (`/work/runtime/src/codegen`). Two compilation units
can influence each other without either importing the other. The list is `/work/design_docs/incremental-builds/14-relations-between-units.md` (rows R1-R77; read
sections 1-5). The reports behind the rows are in `/work/design_docs/incremental-builds/experiments/x15-unit-relations/*/REPORT.md`; use them, do not re-derive them.

The user asks: "Research and explain each of these spooky relationships. Propose ways to fix them all, so they become stable non-spooky relationships."
You have some of the rows. For EACH row:
1. **What the code does and why.** Read the code. Explain the mechanism so that a reader who knows Elm, not this compiler, follows it: a tiny Elm example, before and after.
   Say what the optimisation or check is FOR, and what it gains.
2. **Exactly where the spooky step is**: the one question the compiler asks of the whole program ("does anyone ...", "which is first ...", "how many ...").
3. **The cure you recommend**, precise enough to implement: which function changes, to what. Then alternatives, with why not. A cure must make X depend only on X, on what X
   imports or calls (interfaces and summaries), or on the declaration of a type X uses. It must be a function of the program only: warm build == clean build. Never keep
   anything from an earlier build. A cure that only moves the spookiness (a rank, a tie-break, an election elsewhere) is no cure: say so if that is all there is.
4. **Is the cure sound?** What could go wrong; which invariant (`/work/design_docs/invariants.csv`) it touches. Look for a counterexample.
5. **TRY IT** wherever a prototype is feasible in moderate effort (say, under ~150 changed lines). This matters most: so far no cure has been built. Show (a) the spooky effect
   before and gone after, on the existing case; (b) the test programs still pass; (c) what it does to the compiler's own code (size, functions that differ).
   If you do not build it, say why and what would have to be found out.
6. **Cost**: code size, speed, compile time, work. Mark each statement MEASURED, READ or ESTIMATE.

## Tools (in /tmp/fix; do not edit them, copy if you need changes)
- `./mk.sh NAME` makes `/tmp/fix/v/NAME/project` (source copy with warm caches). Edit `project/src/...`, run it again: builds `/tmp/fix/v/NAME/eco` (~2 min) and `changes.patch`.
  One variant per cure first; combine your surviving cures in one variant at the end. Prefix variant names with your track letter (`a-`, `b-` ...).
- `ECO=/tmp/fix/v/NAME/eco python3 h.py CASES.py OUTDIR [case]`: base, warm, clean; prints which units were redone and whether bytes differ. Case files are in
  `/tmp/rel/{mono,opt,front,codegen,hunt,types}/cases*.py` (same as in x15). `h1.py` is the same with `elm/bytes`. Without ECO it uses the unchanged compiler.
- `python3 e2e.py NAME`: 764 test programs, compared with CHECK lines and with the unchanged compiler's output (18 CHECK lines fail with the unchanged compiler too, that is the harness). `--every 4` for a quick look.
- `python3 self.py NAME`: compiles the compiler's own source with your variant; compares function by function (takes 2-3 min and ~8 GB; it takes the heavy lock).
- A finished example: variant `r77` (`v/r77/changes.patch`).
- Heavy steps take `/tmp/fix/heavy.lock` themselves. Do not run other heavy jobs outside it. Timings on this shared machine are not evidence: do not report speed measurements, I do those at the end.

## Rules
- `/work` is READ-ONLY. Write only under `/tmp/fix/v/<your variants>` and `/tmp/fix/<track>/`. No commits. No `rm -rf`, no rm with globs or variables; move things aside.
- Slow commands: run independent parts in parallel, but do not overload the machine (12 cores, 29 GB, shared by five tracks; use `--jobs 3`).
- Do not claim more than you saw. Say what you did not check. A failed cure is a result: report it.
- Do not start agents of your own.

## Report: `/tmp/fix/<track>/REPORT.md`
Plain English, short sentences, for a reader who has not read the code. One section per row: Example / Why it happens / The spooky question / Cure / Tried? / Cost / Risk. Under 60 lines per row, less for simple ones.
First a table: | row | cure in one line | tried? result | what it costs | remaining spookiness |. File:line for the important places. Your final message to me: the table in short, surprises, failures, what is open.
