# t7-prior-art: what other incremental systems do that the plan does not

2026-12-28. Nothing was built and no compiler was run. Two scripts were run over dumps that already existed.

**Marks.** M: measured, source named. R: read in this project's code. E: estimate or argument.
**W**: source opened for this report. **LR**: read by the earlier review (`design_docs/incremental-builds/experiments/x14-forward-delta/reports/literature.md`,
which lists addresses) and not reopened. **K**: my background knowledge, no source opened; check before relying on it.
"P machine" is the Xeon 6521P container. All P-machine times are one run each, from the first prototype's logs.

## 1. Answer in short

1. **The final hashes are precise. They are computed too late.** Over 26 edits, without the already repaired `nl-e5` case, 220 unit keys changed and 217 of those
   units really had other code (80 and 77 without `x12-e4`); no fragment ever changed under an unchanged key (M, section 3). But the key of a unit can only be made after every pass has run on every spec, and
   making it hashes 44,648 specs again (2.2 s) to find 2 misses. The hash chain is broken between "state section" and "slice".
2. **Action key and content id are already split where the split is easy** (fragments). They are not split for the late passes, which have no action key at all. That is the split to make.
3. **The plan's rounds are the weakest part of the design.** Each round runs all late passes again on the whole grown set. The passes are layered, so a change can be passed on
   *stage by stage*, each spec being worked on once per stage. Document 13, section 5.2 step 5, says this; the plan dropped it. On the logs, the repeated rounds cost 1.0 to 1.2 s on three small edits, 6.2 s
   on `x13-e5` (which would turn from a loss of 3.2 s into a gain of about 3 s, E) and 5.6 s on `x12-e4`.
4. **"Stable" does not mean "right".** A set of facts can agree with itself and still differ from a clean build. Rule 1 covers this for two decisions. The plan needs it as a general rule for every decision with a cycle.
5. **All 1,333 "new" specs of `x12-e4` are the 1,333 "gone" ones under other names** (M). 107 of its 140 changed units are changed only by such renames. The type is hashed into the
   spec's identity. rustc keeps identity and fingerprint apart; here that is a second, separate split.

## 2. What the others do

### Build systems

| System | Key | Stores | Cost and where it fails |
|---|---|---|---|
| **Verifying trace** (*Build Systems à la Carte*, JFP 2020; Shake) LR, W for the library docs | task name + hashes of its direct inputs | hashes only; the value is whatever was built last | early cutoff works. Checking walks the dependencies. Only the last result can be reused |
| **Constructive trace** (same; CloudBuild, Bazel) | same | also the result, for many past inputs | can go back to an older state. More disk |
| **Deep constructive trace** (same; Buck, input-addressed Nix) | hashes of the *terminal* inputs | the result | one lookup, no walk, but no early cutoff |
| **Remote Execution API** (`remote_execution.proto`) W | digest of the Action: command + digest of the input tree | action cache: action to result digests; content store: digest to bytes | all inputs must be declared *before* running. An undeclared read gives stale output; a declared but unused one a needless run |
| **Buck2 dep files** (`rule_authors/dep_files`) W | as above; then changed inputs are compared with those the last run *used* | list of used inputs | "stale output can result" if a used input is missing from the list |
| **ccache direct mode** (manual) W | hash of the source and options finds a *manifest*: lists of (header, hash) with a result for each | several results per source | headers that did not exist but would have been read are not recorded |
| **Nix, content-addressed** (Nix manual; Tweag, "Implementing a content-addressed Nix" part 4) W | the *resolved* derivation: inputs replaced by content paths | a "realisation": derivation output to store path | gives early cutoff. A result that contains its own name needs a placeholder |
| **Go** (`cmd/go/internal/work/buildid.go`) W | action ID; the next step takes the *content* ID | both, in the file: "actionID/contentID" | the installed file is a "one-element cache" |

**Schedulers.** *Topological* needs the order beforehand. *Restarting* runs a task, and puts it back when an input turns out not to be ready. *Suspending* pauses it and builds the input first
(à la Carte). The plan's rounds are a restarting scheduler that starts the *whole set* over, which none of the systems in the paper does (K for that last clause).

### Query-based compilers

- **rustc** (rustc-dev-guide, "Incremental compilation in detail") W. A query node is named by a hash of its key (`DefPathHash` for a definition: a hash of its *path*, never its contents). Its result has a separate 128-bit
  fingerprint. `try_mark_green` goes backward from what is wanted: all inputs green, or run again and compare. Old results are not loaded to compare, only fingerprints. *Projection queries* sit between a large table and
  its readers. Stated costs: hashing results is a main reason why incremental can be slower; the graph is rewritten in every session.
  **Monomorphization:** the full set of instances is *collected every time* and partitioned anew into two units a module, stable and volatile (`partitioning.rs`, W). So rustc does **not** make the mono graph walk or
  partitioning incremental (K for the collector always running). Machine code is reused per unit as a *work product*. After ThinLTO, a module is reused only if it is green *and* its ThinLTO key equals the previous one (`back/lto.rs`, W).
- **Salsa** (book, "The red-green algorithm", "Cycles"; rust-analyzer blog 2023) W. Revisions, backdating (equal result keeps its old revision), durability (one version for each class of inputs; it removed about 300 ms of checking an edit). Cycles
  start from `cycle_initial`, need monotone queries, and stop at 200 iterations with a panic.
- **Adapton / self-adjusting computation** LR. Traces fine steps; first run 1.9 to 29 times slower; without stable names reuse collapses.
- **Roslyn**. Red-green *syntax trees* are about reusing position-free subtrees (K), unrelated to rustc's colours. The useful document is *Incremental generators* (W): project a big input to the small value you need before you combine it.
- **Incremental Datalog** LR. Delete-and-rederive over-deletes, then finds other proofs. Plain counting is wrong on cycles. Counting lost 11.98 s to 0.02 s in one test because its cost followed the stored state.
  Differential dataflow and Laddder keep gigabytes in memory.

### Whole-program optimizers

- **ThinLTO** (`LTO.cpp`, `computeLTOCacheKey`) W. The key of a module's back end: compiler and options, own module hash, exports, for each import the *whole-module* hash of its source and the names taken, then the linkage, liveness and other *decisions* for the symbols it defines or
  imports. The global step is redone in full on summaries. No module hash: no caching. Fails on precision: any change in an imported module spoils the key.
- **GHC** (`GHC/Iface/Recomp.hs`) W. Fingerprint for each declaration, covering its transitive closure; users record (name, fingerprint) pairs, that is asks with a value each. Unfoldings travel in the interface, so they are the "offer" (K). A recursive group is sorted, numbered, hashed as one, then each
  member gets hash(group, position). LR reports an old bug (#18733) from giving all members one fingerprint.
- **Swift** (`DependencyAnalysis.md`, `CompilerPerformance.md`) W. "Provides" and "depends" sets, the latter by instrumenting lookups. Whole-module mode always rebuilds everything.
- **Zig** (`InternPool.zig`) W. Unit: one value or one function *instance*. Dependencies have kinds: source hash, value, type, all names of a namespace, and "the (non-)existence of some name".
- **Scala.js optimizer** (OOPSLA 2016) LR. The optimizer of a method asks the rest of the program only through a few logged questions. 8 to 67 times faster at the median. One method may not depend on another's *optimized* result. State in memory.
- **OCaml flambda**: inlines from `.cmx`; dune's dev profile turns that off with `-opaque` (forum posts, W). **MLton**: whole program, not incremental (K).
- **A C compiler with a function cache placed after inlining** (FTLC issue 541) W. It looks a function up *after* inlining and propagation, and stores references as numbered slots that the current module fills in, so a renamed or moved target still hits.
- **Research** LR. Mercury: on a change, reset the members of the cycle, to top for a greatest and bottom for a least fixpoint. Reviser: clear and propagate again. IncA: DRed on lattices, up to 22 s for one deletion in whole-program points-to. Goblint: once solving was fast, passes over
  the finished solution became the main cost. That is this compiler's situation today.

### Fixpoints

Any fair order reaches the least fixpoint from bottom (Cousot 1977, LR). An old solution may be continued only if it lies below the *new* one. So: process the cycles of the new graph in order; keep one whose equations and inputs are equal; otherwise reset the
whole cycle. The usual stop test "nothing visible changed this round" is unsound for incremental recursion (Yang, Chajed, Reps, *Fixing the Fixpoint*, 2026, LR). Stop when no work is left.

## 3. "Are our Merkle trees working?"

**Measured** with `keys.py` on the slice dumps of a full build for each of the 27 edits (P machine, 2026-12-26, a compiler from *before* the spooky-relation cures; 45,579 specs, 554 units). A unit's key is taken as changed when the set of its specs' symbols and slices is:

| | Unit keys changed | Fragment really changed | Same fragment (wasted) |
|---|---|---|---|
| 25 edits, without `nl-e5` and `x12-e4` | 80 | 77 | 3 (`x12-e5`, `x13-e3`, `x13-e8`) |
| `nl-e5` (constructor added) | 118 | 2 | **116** |
| `x12-e4` (record field added) | 140 | 140 | 0 |

- **No key was equal with a different fragment,** in any edit. (Two full builds compared; this tests the keys, not the store.)
- The `nl-e5` waste is gone in today's compiler: 6 misses (M, `pm/log/all-full-nl-e5.log`), after slices stopped covering layouts of types that are only passed on. That is a "projection" in rustc's sense.
- Changed specs nearly always change in `c1`, their own node (1,630 of 1,643 without `x12-e4`; the other 13 all in `nl-e5`). So the decisions of the late passes show in the node itself.

**What does not work** is not the hash but its place:

| Step of the chain | Action key made from | Content id of the result | Cutoff today |
|---|---|---|---|
| module to typed graph | source + interfaces asked | bytes | yes |
| spec record | filing key + facts read (verifying trace, `ReadSet.elm`) | none stored; "taken" or not | per spec, checked one by one: 55,594 of 55,596 taken after `nl-e1` (M) |
| **late passes** | **none** | **the slice hash is this** | **none** |
| code generation | unit key (hash of slices) | fragment hash | yes: 580 of 582 |

The slice hash is an *action key for code generation* and at the same time the *content id of what the late passes made*. It is used only as the first. A Merkle tree saves work only if a parent's hash can be known without rebuilding the children.
Here every leaf is made and hashed anew.

### Reading (a): action key against content id

For a part, the late passes would get an action key: `H(stamp, content id of the part's records, answers to its asks)`, and the value is what the plan calls Results (slice hashes, unit key).
- The asks are known only after a run. ccache's manifest solves this: look up by the part's own content; find a list of ask-lists; take the one whose answers all hold.
- The plan's asks + results *are* this, but as a verifying trace with one entry, the last build. That is Go's "one-element cache". The state file is one too: it is found by the name of the entry module (`Store.elm`, `StateEntry`; R). Undoing an edit or switching a branch finds all
  *fragments* again but no facts.
- With immutable parts named by content and a small mutable index (as Git's objects and refs), **giving up no longer makes the store wrong**: old parts stay true, only the index is behind. Document 13 section 5.2 left that problem open.
- A trap: the answers are themselves results of late passes, and parts ask each other both ways. So one key for all late passes is circular. It has to be a key for each *layer*, made from answers of earlier layers. Hence technique 1 below comes first.

### Reading (b): identity against fingerprint

A spec's symbol is `H(global, full type, lambda sets)` (`StableNames.elm`). A record's full type holds its fields. So adding a field to a widely used record gives every spec that mentions it a new *identity*, and "changed" shows up as "gone + new".
- **M** (`rename.py`, same dumps): `x12-e4` has 1,333 new and 1,333 gone specs, and they pair up completely by function name. 107 of the 140 changed units hold renames only, 33 also a changed spec of the old name. In 26 other edits the most is 11 new, 4 gone.
- With rustc's split the identity would be `(global, a name for the instance)`, the full type would be in the *fingerprint*, and a spec that only passes the record on could keep its code.
- What it would *not* do: remove the true changes. Field positions shift, so code that takes the record apart does change. How many of the 107 units would be equal but for names is **not known**. In all 500 pairs that could be matched one to one, `c1` differs, but `c1` contains the names, so this says nothing.
- Risk: with the type out of the symbol, two ABIs can share a symbol. The slices cover signatures (`c4`), so a caller would be redone; the link has no second check.

## 4. The plan's concepts and their nearest relatives

| Plan | Nearest known thing | What the known one does differently, and why |
|---|---|---|
| **Part** (module or 256-spec bucket) | rustc codegen unit; ThinLTO module | rustc has stable and volatile units, since new instances appear in library modules through user edits. Here too: in 8 of 27 edits package units changed, mostly `Array` and `List` buckets (M, `pkg.py`). Hash buckets already limit it |
| **Offers** | GHC declaration fingerprints; interface + unfolding | GHC's covers the transitive closure, so a reader checks one hash. Offers are shallow, which is more precise but needs propagation |
| **Asks, one hash for each part pair** | GHC usages; Swift "depends"; Buck2 dep files | GHC keeps a value for *each name*, so it can say which one changed. The plan's single hash is smaller, but a mismatch has to be resolved by reading the part. The prototype read about 6.5 MB of askers in each round of `nl-e1`, 0.25 s (M) |
| **Not among the asks: absence** | Zig's "(non-)existence of a name"; ccache's known gap | rule 3 covers it for named cases. Zig makes it a dependency *kind* |
| **Adds** | Goblint's write-only globals; ThinLTO summaries | the same idea. ThinLTO redoes the union in full, the plan by key |
| **Decisions** | ThinLTO resolutions in the key | ThinLTO never stores a decision as an *input* for the next build. It decides anew each time. That is why it cannot drift |
| **Index** | rustc dep graph; Shake database | rustc loads and rewrites it whole. Here 2.2 MB, 0.06 s to read (M), so affordable |
| **Rounds** | restarting scheduler; naive (not semi-naive) Datalog | semi-naive works only on what is new. A round here repeats all |
| **Rule 1** | Mercury; Salsa `cycle_initial`; restart by component | the same, and right |
| **Give up** | Pluto's fallback at half of the sources; Datalog's full run | the same. Pluto also decides from counts beforehand |
| **Verify mode, dry run** | rustc's fingerprint checks for reused results (K) | rustc keeps a cheap check on in normal use. The plan could recheck one random part in each build |

## 5. Techniques worth trying, ranked

**1. Go through the stages once, in order, instead of in rounds.**
- *Build:* for each layer (representation, inline, live, staging, lambda members, annotation, tables, slices): run the new specs; compare that layer's facts; add the askers; bring *only the added specs* through the earlier layers; go on.
- *Why it is legal:* no stage reads a later stage's result (document 13, 4.2, argued there). For the inliner: "the body copied into a caller is the callee's body before any round of rewriting", and candidates are computed once beforehand (`InlineSimplify.elm:52-56`, R). Fresh names are numbered per
  node; only the lambda counter runs across nodes (`:1942-1946`, R), so a second batch must start its lambda ids after the first.
- *Saves:* at least everything but the last round, since the last round is one pass over the final set. From the logs (M, sums mine):

| Edit | Rounds, s | Not needed | Skipping build then (E) | Full |
|---|---|---|---|---|
| `nl-e1` | 1.16 + 1.47 | 1.16 | 14.7 | 20.2 |
| `nl-e2` | 1.18 + 1.41 | 1.18 | 14.4 | 20.0 |
| `x13-e9` | 0.98 + 1.33 | 0.98 | 14.2 | 19.5 |
| `x13-e5` | 3.01 + 3.20 + 3.42 | 6.21 | 18.4 | 21.5 |
| `x12-e4` | 5.63 + 5.86 | 5.63 | 46.7 | 46.1 |

- *Needs:* passes that take "these specs, with these tables". The prototype's functions nearly do. Rule 4's better comparison removes `nl-e1`'s second round anyway, so do not count that saving twice.
- *Kill it cheaply:* in the prototype, log at the end of each stage which facts already differ. If the facts that start round 2 are known only at the slices, there is nothing to gain. For lambda members they are known at `memberIndex`, after about half of a round. A day's work or less for a person (E).

**2. Decide on summaries, and skip the decision when its inputs are equal (thin link).**
- *Build:* store for each part what representation choice, type comparison, contributions and settles read; hash the union; if equal, take the stored choices. If not, solve in full on the summaries, not key by key.
- *Saves:* up to 1.2 s (choice) and 0.6 s (types) in stage 3; contributions 1.0 and settles 0.65 in stage 4. All are ceilings (M for the phases).
- *Why not key by key:* the choice depends on the solver's path (document 13, 4.1). A full solve cannot drift. `RepresentationChoice.choose` already takes only facts, not nodes (`Steps.elm`, `representation`, R).
- *Kill it cheaply:* time `factsOfNode` + `inputsOf` against `choose` alone, and count over the 27 edits how often `inputs` is equal. If most of the 1.2 s is `choose` *and* the inputs usually differ, it fails. The earlier review counted 6 of 15 edits with equal unions, for another union.

**3. Read nothing that is not asked for (rustc: fingerprints without results; Salsa: durability).**
- *Build:* a hash for each state section over what its records read; if it holds, accept the section without decoding nodes. Nodes of unneeded parts stay bytes.
- *Saves:* part of load 2.4 s and loop 1.3 s; also install and prune. The plan has this as optional stage 5. In the literature it is what everything else rests on: work skipped later is only a gain if its input was not loaded.
- *Limit:* document 13 found `nl-e1`'s 536 nodes in sections that hold 29 % of the file.
- *Durability by package will not do as such:* 8 of 27 edits change package units (M). It works for *definitions* of packages, not for their specs.
- *Kill it cheaply:* split the 2.4 s into read, parse, decode and check. (Track t1 looks at this.)

**4. A manifest for each part, several entries, parts immutable (ccache, constructive traces).**
- *Saves:* nothing on a first edit. An undo or a branch switch becomes a hit, and a build that gives up leaves the store usable. It also makes "chains of edits" simpler to get right: nothing is updated in place but the index.
- *Needs:* technique 1 (keys for each layer), and content ids that hold no run numbers. The `StoreSweep` manifests can clean up.
- *Kill it cheaply:* offline, on dumps: base, edit, base again. Count parts found by content. If real use seldom goes back, leave it.

**5. Identity apart from fingerprint, or fragments with slots (rustc; FTLC).**
- *Build:* either name a record in a symbol by its alias where there is one, with the fields only in the fingerprint; or store fragments with numbered symbol slots that the bundle writer fills in.
- *Saves:* only on edits like `x12-e4`, but those are the slowest builds there are (46 s). At most the 107 rename-only units, and the retranslation of those specs only with the first form.
- *Kill it first:* write the slices of `x12-e4` with each renamed symbol and the changed record replaced by a fixed word, and count units whose slices become equal. Under about 40 of 107: drop it. (Track t4 has this edit.)

**Not a time saver but a condition for all of them: one way to read the rest of the program.** Scala.js, Swift, Zig and rustc all let the *reader function* write the dependency down. The plan writes asks from knowledge of the passes, rule by rule.
A context whose lookups return *known, absent or not loaded* and log the question would make rules 2, 3 and part of 5 hold by construction. The state file already has this for the work loop (`Engine.noteRead`, `ReadGuard`, R).

**Not worth trying:** differential dataflow or Laddder (memory, no elections); continuing old fixpoints (wrong); red-green checking of every spec (visits everything, which is S15c); a server alone (measured before: no gain).

## 6. Known traps, and whether the plan guards against them

| Trap | Known from | The plan |
|---|---|---|
| **An unrecorded read** | Swift: "tantamount to a debug-time miscompile"; Buck2; ccache | Dry run and planted faults. Good, but it finds only what the edits reach: three faults were in edits 8 to 27. Add logged reads |
| **Self-consistent but wrong.** Two unchanged parts can support each other's old answer | `f` calls itself and `main` stops calling it; plain counting in Datalog | Liveness, call cycles, `$sret`, `$psplit`, `$hashed` are covered. **Missing: a list of all decisions with a cycle, and the rule for each.** Constant thunks refer to each other; lambda-member groups too |
| **Stopping because nothing visible changed** | Yang, Chajed, Reps 2026 | Step 4 stops on equal offers. Better: stop when no spec, fact or question is left |
| **Fingerprint of something unstable** | rustc spans; GCC counters; GHC recursive groups | Listed in "What the first attempt taught". Add GHC's scheme if a cycle is ever hashed as one |
| **Bookkeeping dearer than the work** | Stratego: clean build +91 %; Pluto 3.3 s; S15c | Limits in each stage and a counter. But 2.0 s before the first round still goes over everything (M), and so does each round's reading of all askers |
| **Decisions that are not monotone** (budgets, exactly one, inline-once, elections, ties by SpecId) | Datalog: put them in a layer of their own | "Exactly one" is in rule 3. Give each a layer, compute it from *all* candidates in the index, never continue it |
| **Drift over many builds** | Goblint; Microsoft's incremental LTCG | Not tested: the prototype never writes facts back. Random chains are the test; document 13's toy needed 5,334 builds to catch one planted fault |
| **A decision stored as an input** | ThinLTO avoids it | `$sret` answers and lambda facts are. Store with each a hash of what it was decided from, so that a check needs no history |
| **Old store after giving up** | (technique 4) | Not mentioned in the plan |
| **A new match, not a lost one.** An edit elsewhere *enables* an optimization | Pollock and Soffa; Cooper et al. miss it | Needs the absence asks. Rule 3 names two cases |

## 7. Is this the design the literature would recommend?

Half of it. For a process that starts cold and must match a clean build byte for byte, the literature points to ThinLTO's shape: compact summaries for each module, the global decisions solved *in full* on them, and per-module work keyed by its own content and the decisions it uses. The plan's parts, adds, decisions and keys are that
shape, at a finer grain, and I would keep them. "Rounds until stable" is not from there. It is a way to find out what a layered program could say in order, and it makes a correct result depend on guessing every way in which a stable state can be wrong. A demand-driven query system
(rustc, Salsa) would give recorded dependencies and exact scheduling for nothing, and is what one would choose for a new compiler. Here it would mean rewriting passes that map over an array of all nodes into functions of one spec with a threaded memo table: about 28,000 lines in the 23 files of the late passes, prune and slices (counted with `wc`),
in a language without hidden mutation, with a graph that has to be loaded in each process and, by the rustc guide's account, costs a few percent and much hashing. Even rustc collects the instances anew each time. I would not adopt it. I would take its two cheap parts, logged reads and
stage-by-stage scheduling, and ThinLTO's full solve on summaries. No published system does all that this plan wants: from disk, per function, across processes, equal to a clean build (LR, and one more search found none). So the dry run is not a formality.

## 8. Changes proposed to the plan

1. Design step 4 and rule 3: replace "the passes run again on the larger set" by stage-by-stage propagation. Add the measurement of technique 1 to stage 2.
2. "What is stored", Decisions: with each, a hash of what it was decided from. Add a table: every whole-program decision, whether it can have a cycle, and how it is redone.
3. Stage 3, representation choices: skip when the summarized inputs are equal, else solve in full. Not key by key (against step 2 of the design).
4. Asks: one context through which passes read, answering known, absent or not loaded.
5. Parts immutable and named by content, the index the only thing replaced. Say what a build that gives up leaves behind.
6. Move "state file by section" from optional to directly after stage 3, or say why not.
7. Risks: record edits rename specs (1,333 in `x12-e4`), with the experiment of technique 5.

## 9. Not verified

- The dumps of section 3 are from before the cures. Today's compiler has 173 misses for `x12-e4` against 140 there; I did not look into why.
- The savings of technique 1 assume that a stage-by-stage run costs what the last round cost. Batches have overhead that I did not measure, and the memo of the slices must survive between batches.
- Statements marked K. The paper *Build Systems à la Carte* itself could not be opened again (binary PDF); its content is from LR and the `build` library's documentation. GHC's wiki, Buck2's DICE pages and the Go compiler's handling of inline bodies were not reachable or not found.
- LR's papers were not read again.
- That stages never read later stages is document 13's argument. I confirmed it only for the inliner's bodies.

## 10. Sources opened for this report

- `remote_execution.proto`, github.com/bazelbuild/remote-apis
- "Dep files", buck2.build/docs/rule_authors/dep_files
- ccache manual, ccache.dev/manual/latest.html
- "Content-addressing derivation outputs", nix.dev manual; Tweag blog 2021-12-02 (nix-cas-4)
- `buildid.go`, github.com/golang/go
- `Build.Trace`, hackage.haskell.org/package/build-1.1
- "Incremental compilation in detail", rustc-dev-guide; `rustc_monomorphize/src/partitioning.rs`; `rustc_codegen_llvm/src/back/lto.rs`; RFC 1298
- Salsa book: "The red-green algorithm", "Cycle handling"; rust-analyzer blog "Durable incrementality" (2023-07-24)
- `llvm/lib/LTO/LTO.cpp`; `GHC/Iface/Recomp.hs`; Swift `docs/DependencyAnalysis.md`, `docs/CompilerPerformance.md`; Zig `src/InternPool.zig`
- Roslyn `docs/features/incremental-generators.md`; FTLC issue 541 (github.com/rysana-os/ftlc)

Large pages were read through a summarizing fetch tool, so quotations should be checked before they are used elsewhere.
Scripts: `keys.py`, `rename.py`, `pkg.py` in this folder. Their input: `/tmp/claude-1000/s/554245935069/scratchpad/corpus/*.slices` (another session's folder, only read).
