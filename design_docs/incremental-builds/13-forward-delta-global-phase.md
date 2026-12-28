# 13: Running the global phase on a change

**Status:** research and design, 2026-12-27. Nothing here is implemented in the compiler. It follows
`plans/incremental-front-end-05-skip-global-phase.md`, whose step S15c was correct but too slow, and
`plans/incremental-build-costs-00-master.md`, which left "about 19 s of a build, whatever the edit".

**Marks:** **M** measured, **R** read in the source, **E** estimated, **A** argued. Measurements are of the compiler
compiling its own source to a bundle in optimized mode, on a 12-core Intel i5-12600H with 29 GB, unless stated.

**Evidence:** `experiments/x14-forward-delta/` holds the eight reports, a test compiler, the replay engine and the test cases.

## 1. The answer in short

1. **A small edit costs what no edit costs.** No change: 18.0 s. A one-function edit: 18.3 s, for 6 of 58,387 specs translated
   again and 2 of 589 units generated again (M). The caches save *computing* unchanged code, not *visiting* it.
2. **Finding what an edit affects can be made proportional to the edit.** An engine outside the compiler replayed 21 edits both ways on the
   compiler's real data. For 20 of them it reads 3 to 14 MB of a 72 MB store, about 0.14 to 0.42 s in Elm (E, from measured rates). Given
   the changed facts and the new decision values from a build of the edited program, it missed nothing (M). *Solving* on a change is not shown.
3. **Expected end point:** about 3 to 5 s for small edits (E). A new field in a widely used record gains little or nothing.
4. **Correctness comes from one rule:** finish the change set of a stage before the next stage starts, and reuse a decision only if its
   *inputs* are equal; otherwise solve it from its start. "Continue from the old answer" is wrong in general.
5. **The unsolved cost is making the stored facts for the whole program,** about 13 s today (M). It is paid by the first build, and by any build that
   gives up and refreshes the store. Until that is cheaper, the skipping stage can make the average build *slower*. It must be settled first.
6. **Two steps are worth doing now:** a prototype that saves 1.5 s on every build (M), and reusing the bundle when the program did not change.

## 2. What happens today, by example

A imports B. A specializes `B.foldTwice` and inlines `B.bump`. (M: a 25-spec program, 12 edits, each output byte-identical to a clean build.)

| Edit | Modules compiled | Specs translated | Units generated |
|---|---|---|---|
| Private body in A | A | 1 | A |
| Private body in B | B | 1 | B |
| Body in B that A inlines | B | 1, B's own | **A only** |
| Generic body in B, used at two types | B | 2 | B, and A if it becomes small enough to inline |
| A asks for a new instance of B's generic | A | 2 | A, B, one descriptor pool |
| New constructor in a type of B | A, B | 2 | A, B, one descriptor pool |
| Comment | that module | 0 | 0 |

An edit in A never rebuilds B from source. B's typed graph is read from `B.ecot` in every build, its specs come from the solver's
state file, and its code from the fragment cache.

**The summaries that exist, and what they decide:**

| Level | Reused if |
|---|---|
| Module | its source is equal, and so are the parts of its imports' interfaces that it asked for |
| Spec | its own body is equal, and so are the interface and lambda-set signature of everything it names. Never a callee's body |
| Output unit | the slices of all its specs are equal. A slice is a hash of everything the spec's code is generated from |

In the inlining row the compiler learns that A is affected only at the slices, after every whole-program pass has run on every spec.

**Where 18.7 s after `nl-e1` goes (M, one run):**

| Part | s | | Part | s |
|---|---|---|---|---|
| Before monomorphization | 1.7 | | Representation | 2.1 |
| State file load | 2.5 | | Inline and simplify | 0.8 |
| Work loop, signatures, set-up, file write | 1.7 | | Global optimization | 2.6 |
| Contributions | 1.0 | | Slices | 1.9 |
| Settles, merge, prune, naming, checks | 2.8 | | Rest of code generation, other | 1.5 |

Garbage collection is 0.9 s of the total.

## 3. Why the last attempt was slower

S15c chose well (1,027 of 56,094 nodes) and its output was right. It spent about 25 s to avoid 9.5 s, because it asked every spec "did you
change?": a 42.7 MB file read whole and digests of every spec, in each round. This is a known pattern. Pluto spent 3.3 s confirming an unchanged
build graph, and under 1 ms once it started from the changed files. Salsa spent about 300 ms per edit revalidating libraries, and cured it with one
version per group of rarely changed inputs. The test compiler reproduces it: at 47,833 specs, comparing digests touches 1,421,471 facts, and going forward from the
change about 120, for the same result (M).

**Requirement 1:** no step looks at each spec, except on a compact integer graph.
**Requirement 2:** no ordinary build makes facts for the whole program.

The literature review found no published system that reuses whole-program decisions per function, from disk, between processes, with output equal to a clean build. ThinLTO and GCC
redo the global step on summaries; Scala.js and Laddder keep their state in memory; Microsoft's incremental link-time code generation and Goblint accept other results.

## 4. Correctness

### 4.1 What chaotic iteration gives

Let a decision be the least fixpoint of a monotone `F` on lattices of finite height.
- **Order is free.** From the bottom, every fair order of evaluation ends at `lfp F`.
- **A start `s` is legal if `s <= lfp F_new`.** An old solution may be continued only if it lies below the *new* one.
- **"The old answer still fits" is not enough.** If `f` calls itself and `main` stops calling it, "f is live" is still a fixpoint, and the wrong one.
- **Growth of the program is not growth of the equations.** In a minimal example an edit only adds a call. A kernel now sees a wrapper type, so it is no longer
  erased, so a function becomes too big to inline, so a parameter split loses its only outside reason but supports itself. Continuing gives wrong output (M, test compiler).
- **Several of Eco's decisions are not least fixpoints.** Struct returns are a greatest one (`StructReturn.elm:413`, R). Wrapper erasure, null words and
  tagged unions depend on the solver's path (A). Elections, "exactly one spec matches" and consensus tests are neither.

Continuing would gain nothing anyway: solving only the touched cycles from their start cost a median of 0 evaluations (M, test compiler).

### 4.2 The rule

No stage reads a later stage's result; only the work loop feeds itself (A; a reviewer tried to break this and could not).

| Kind of decision | Reuse if | Otherwise |
|---|---|---|
| Result of one spec | every fact it read is equal | run it again |
| Plain union over specs | no entry's support count went from or to zero | those entries are the change |
| Table whose entries carry a value (ports, hoists) | the contributors of the key are equal | decide the key again |
| Election, uniqueness, consensus | the candidates of the key are equal | decide the key again from all candidates |
| Count or threshold (buckets of a module) | the result of the threshold is equal | redo the group |
| Fixpoint | inputs and equations of the cycle of *its own* dependencies are equal | put that cycle back to its start and solve it |
| Path-dependent solver | all inputs are equal | solve the whole decision from its start |
| Live sets, call cycles | never | full mark and full search on integers, about 0.06 s |

Only *changed values* go on to their readers.

**Theorem.** Under assumptions A1 to A11 of the toy report (section 5.5), output and stored state after any sequence of edits equal those of a clean
build. *Sketch:* induction over builds and, within a build, over stages. A result that is kept read only equal facts. A decision's inputs are equal to clean by the
earlier stages, and the table decides it correctly from them.

**Four assumptions do not hold in Eco today** and must be made true:
- *Every fact read is recorded.* Unproven, and the largest risk. The inliner, for one, records copied bodies only when reporting is on.
- *Stored facts hold no run-local number.* False: hoisted constants are compared with raw type variable numbers.
- *Decisions see only contributions.* False: arities of members, constructor origins through aliases, and type declarations are read directly.
- *A build fails only because of live code.* False: `Debug.log` in an unused function fails an optimized build.

### 4.3 Channels that a design must cover

Each of the first five changes the code of a spec that was not edited, or the result of the build, by a route that is easy to miss. They were reproduced with today's
compiler, which handles them correctly (M; `channels/`, run `h.py`).

| Channel | Example |
|---|---|
| **Facts of unedited modules change** | `B.f = C.g1` becomes `C.g2`: A's code changes, but `B.f` has no spec, so no spec reads the changed fact. Also eta expansion, by the size of a callee, and signatures passed on by a middle module |
| Kernel forwarder with the least symbol in the program | An edit in `AaUp` changes which function the unrelated `Mid.conv` calls |
| Names of hoisted constants | A constant added in `Aaa` renames the one `Zed` uses |
| Second prune, after inlining | A function loses its last use only once inlining has run |
| Checks outside the live set | `Debug.log` in unused code |
| Declaration of a type | References and contributions are equal, the layout is not (M, on replays) |
| Call cycles | An edit elsewhere closes a cycle and an unchanged function may no longer be inlined. Without this the engine missed 12 of 14 units (M). The search must follow the merge (R) |
| Three run tables outside `Contribution.Part` | `muTied`, `flexCtorSpecs`, `ports` (R) |
| Constructor cells keyed by bare name | Unrelated constructors with one name interact (R) |
| Exactly one match | `matchSpec`, `papResolve` in `AbiCloning`, over the specs alive after inlining (R) |

**The 27 corpus edits expose none of the first five as far as we know.** More channels may exist: no one read every pass in full.

### 4.4 Evidence for the rule

- Test compiler: 171,691 random edit builds on its final code; output, state and indexes equal to a separately written clean compiler (M). All 33 planted
  faults were caught, but one needed 5,334 builds. It lacks the first three channels above.
- Real data: 42 replays missed no unit, spec or fact, under the condition in section 1. In two chains of 30 and 8 edits on one store, 35 of 38 steps equalled a clean store and both ends did. The
  other three, all at `x12-e4`, differed in six records, because merge ties fall back to SpecId (M).

## 5. The design

### 5.1 The store

One file, read by page and updated in part. Facts are named by stable keys.

| Part | Size (M) | Read |
|---|---|---|
| Graph as integers: references before the merge, call edges after it, references after inlining | 2.7 MB in the prototype | whole, every build |
| Shards, one per output unit: records, contributions, mentions, bodies read by the inliner | 32 MB, median 29 KB | units reached |
| Fact index: fact to value, support count, reading units | 37 MB | by page |

- A type has three facts: its declaration, its constructor layout and its representation. With the last two combined, `nl-e5` dirties 137 units in place of 10 (M).
- For a lambda-set member the *decision* is stored, not a digest of the closures behind it.

### 5.2 A build

1. Compile the edited modules. Run the module-level checks.
2. **Definition facts:** alias targets, arities, size classes, signatures and declarations, per module in import order, until none changes. Facts of
   unedited modules can change here. `DefFacts.elm` already works this way, in about 0.13 s after 0.35 s of pre-mono passes (M).
3. If no fact changed, reuse the bundle.
4. Open the units that read a changed fact, and translate those specs again. New specs are discovered from `main`.
5. Go through the stages **in the compiler's own order**: first mark, settles, merge, call cycles, representation, inlining, second mark, global optimization, tables, slices, units.
   In each: update counts, decide the touched keys, run the reached specs, pass on changed values. A spec that comes out equal stops there.
6. Generate the units whose key really changed. Write the bundle, then the store under a new generation.

**Giving up.** A build takes today's path if a decision has no incremental form yet, or if the change reaches too far. Knowing this is cheap. *Its consequence is not:*
the store then describes an older program. Three ways out:
- make all facts again: about 13 s today;
- drop the store: the next build pays;
- keep the old store as a snapshot and compare the next build with *that* program. This costs nothing at once, but the reason for giving up stays in the difference until the store is refreshed, perhaps after the output is written.

Which one is a decision for step 2 below. The third is an idea, not tested.

## 6. Steps

| Step | What | Time after it | Go on if |
|---|---|---|---|
| **0. Cheaper fixed work** | `lazy-fingerprint.patch`: closure prints and layout keys only when needed | **16.5 s** from 18.0 (M, 5 pairs, equal bundles); 16.6 from 18.3 after `nl-e1` (4 pairs); development mode 12.1 from 13.2 (3 pairs). About 16 s with the purity analysis and the number search (E) | the test suites pass; they have not been run |
| **1. Program cutoff** | Reuse the bundle if no definition fact, declaration, alias, setting or port changed | unchanged program: about 0.5 s with a position-free hash made per compiled module, about 2 s with the hashes of today (E). Catches 2 or 3 of the 27 edits | - |
| **2. Only write the store** | The facts in their final compact form, from an ordinary build. No engine, no reuse | slower while testing | it adds at most about 5 s to a build that makes all facts |
| **3. Shadow mode** | The engine beside the full path, reusing nothing; every prediction is compared. **Its input is computed from the edited modules alone** | slower while testing | the engine takes at most 0.4 s after `nl-e1`, and no miss is left unexplained |
| **4. Skip the late passes** | One decision at a time; a decision without an incremental form gives up | 7.5 to 9.7 s when the build does not give up (E) | enough builds do not give up, see below |
| **5. State file by spec** | Read single nodes on demand. Needs a new format: `nl-e1` needs 536 nodes, but they lie in sections holding 29 % of the file (M) | about 3 to 5 s for small edits (E) | - |

**The break-even of step 4 (E).** With 13 s to make the facts again after giving up, 59 % of builds must not give up, or step 0 alone is faster. With 5 s it is 36 %. This is why step 2 comes before
everything that is expensive to build.

**Why step 4 grows and is not a single test.** A simpler idea is to ask once, after translation, whether the changed specs tell the rest anything new. Its
strict form, equal references and contributions, held in 16 of 42 replays and was **wrong in 4**. A safe form held for 3 of 21 edits, and for 9 or 10 after loosening it with hindsight. Going forward stays small for 20 of 21.

**Left out on purpose:** loading typed graphs and ids on demand. It saves at most 1.4 s and needs new identities for globals and lambdas.

### Who gains, and who pays

- **The first build** gets about 14 to 30 % slower (E), again after each change of compiler or setting, unless step 2 finds a cheaper form.
- **Development mode** takes 13.7 s after `nl-e1` (M). There is less to gain, and several hard decisions are off there. The replays were not made in this mode.
- **Small projects** gain nothing: two modules build in about 0.2 s. The store should be off below some size.
- **Disk:** 72 to 77 MB more for each compiler and mode, beside 95 MB of `eco-stuff`. **Memory** was not studied.

## 7. Testing

- One hand-made edit for each edge between stages, in both directions. The cases in `channels/` are the first of them.
- Dropped-edge faults: remove one kind of dependency at a time and require a failure.
- Chains of edits on one store, compared with a clean store after *every* step.
- Reads only through recording accessors, so that an unrecorded read does not compile.
- The random test must be large: a gate of a few dozen edits would probably have missed one of the 33 faults.

## 8. Considered and set aside

| Alternative | Finding |
|---|---|
| Compiler server or heap snapshot | At most about 5 s alone (E); the whole-program passes still run. Possible later |
| Threads | Elm code in Eco has none that can be used (R) |
| Continuing old fixpoints | Wrong in general, and gains nothing (4.1) |
| A digest per spec | S15c |
| Differential dataflow for the whole phase | Keeps its state in memory; does not fit elections and path-dependent solvers (A) |
| Giving up cross-module decisions in development mode | Saves little alone (E), and changes what "clean" means |

## 9. Open questions

1. How cheap can making all facts become? This decides the project (step 2).
2. Are the recorded dependencies complete? (step 3)
3. What does deciding key by key cost in Elm, and does it reach the clean decisions?
4. How many ordinary builds give up? The corpus was made to stress the compiler. Some tens of real edits should be counted.
5. A store that survives a crash. The prototype overwrites pages in place.
6. Can a warm build succeed where a clean one reports polymorphic recursion? That check follows the first scheduler of each spec (R).

## 10. Sources that shaped this

Cousot and Cousot 1977 and Cousot's report RR 88 (chaotic iteration); Doeraene and Schlatter 2016 (Scala.js); LLVM ThinLTO; Konat, Erdweg and Visser 2018 (Pluto); the
rust-analyzer notes on Salsa's durability; Szabó et al. (Laddder); Goblint; Motik et al. 2019 (Datalog maintenance). Addresses, and the papers that could **not** be
opened (Burke and Torczon 1993, both CGO 2017 papers, Bourdoncle 1993), are in `experiments/x14-forward-delta/reports/literature.md`, section 8.
