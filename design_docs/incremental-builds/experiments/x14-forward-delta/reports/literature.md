# How others made whole-program compilation incremental, and what transfers to Eco

Track: literature. Date: 2026-12-27.

## 0. How to read this report

Eco's global phase (from loading typed graphs to code generation) costs 18.8 s when nothing changed and 19.2 s after a
one-function edit, against 94.9 s for a clean build (READ, `benchmarks/incremental-build-baseline.md:223-225`). An
earlier attempt to skip unchanged specializations, called S15c, chose the right 1,027 of 56,094 nodes and gave correct
output, but took 42.5 s where the build without it took 26.6 s (READ,
`plans/incremental-front-end-05-skip-global-phase.md:1842-1850`). This report asks what published systems did about the
same problems.

Every claim carries one of these marks.

- **READ**: I read it in the source named. For papers I read the relevant sections, not every page.
- **READ (abstract)**, **READ (search)**, **READ (second-hand)**: I saw only the abstract, only a search engine's
  summary, or only another paper's description. Treat these as weaker.
- **ARGUED**: my own reasoning.
- **ESTIMATE**: a number I derived; no experiment supports it.

I ran no compiler experiments, so nothing here is MEASURED. All speed-ups are the authors' own, on their machines.
Section 8 lists the sources with their addresses and those I could not open.

Three terms recur. **Early cutoff** means that when a recomputed result equals the old one, nothing that depends on it is
recomputed. **From-scratch consistent** means that the incremental result equals a clean run's. A **fact** is anything one
part of the program tells another, such as a function's inlinable body, a type's layout, or a lambda-set member.

## 1. The short answer

1. **No system I found keeps a whole-program optimizer byte-identical, on disk, between processes, with per-function reuse
   of its decisions.** The systems split into two groups. Compilers that work between processes (ThinLTO, GCC) redo the
   global decision step in full on small summaries and reuse only the code generation. Systems that update the global
   decisions themselves (Scala.js, Laddder, Goblint, differential dataflow) keep their state in memory, or give up equality
   with a clean build, or both. Eco wants a combination that is not proven anywhere. (ARGUED, from the sources below.)
2. **S15c's failure is a known failure with a known cure.** At least six independent sources report bookkeeping that costs
   more than the work (section 6). The cures agree: start from the list of changed things and walk forward; never visit
   something in order to learn that it did not change; and group stable things so that one comparison covers thousands.
3. **For the decisions themselves, solving in full on compact input is usually right.** ThinLTO, GCC and Zig all do so.
   What must become incremental is loading, hashing and rebuilding the input to the solve, not the solve.
4. **The correctness rule for fixpoints is short.** A chaotic iteration may start from any state that lies below its own
   image and below the new least fixpoint. An old solution qualifies after growth. After shrinkage, every
   strongly connected component that lost something must restart from bottom. Section 4.1 gives the argument.

## 2. Recompilation analysis and whole-program compilers

### 2.1 Cooper, Kennedy and Torczon, "Interprocedural Optimization: Eliminating Unnecessary Recompilation" (1986) — READ

- **Mechanism.** The compiler of R^n annotates each procedure and call edge with the interprocedural facts it was compiled
  under. After an edit the facts are updated, and a procedure is recompiled only if the new facts fall outside what the
  old code tolerates.
- **What is cached.** Object code per procedure, with sets such as "may be aliased", "may be modified" and "must be constant".
- **Affected set.** The paper offers three precisions: compare with the facts of the last compilation; ignore facts about
  names the procedure does not mention; or have the compiler record exactly which facts it used. Only sets that changed
  during the update are tested, so the number of set operations is proportional to the region of changed information.
- **Shrinking.** Direction matters. A "may" fact invalidates only when something is added, and a "must" fact only when
  something is removed.
- **Equal to a clean build?** No. The code is correct, but a new optimization opportunity does not trigger recompilation.
- **Numbers.** None for running time.
- **For Eco.** Two ideas transfer: testing only changed sets, and recording exact use. The one-directional test does not,
  because Eco must also recompile when code could become better.

### 2.2 Burke and Torczon, "Interprocedural Optimization: Eliminating Unnecessary Recompilation" (TOPLAS 1993) — NOT OPENED

The publisher and one mirror refused automated access. According to Chambers, Dean and Grove (READ, second-hand), the
approach recomputes the interprocedural summaries from scratch after each change and then applies the recompilation
tests. That is the same split as ThinLTO's.

### 2.3 Pollock and Soffa, "Incremental Global Reoptimization of Programs" (TOPLAS 1992) — READ (abstract)

The method is driven by the change. It finds the optimizations that an edit has made unsafe and also those that it has newly
enabled. I could not open the text, so I have no numbers or cost model. The second half matters to Eco: equality with a clean
build requires looking for new opportunities as well as broken ones.

### 2.4 Smart, smarter and smartest recompilation

**Tichy, "Smart Recompilation" (TOPLAS 1986) — READ.** When a context (an interface) changes, the old and new versions are
compared to give a *change set* of added, changed and deleted declarations. Each unit has a *reference set* of the
declarations it used. A unit is recompiled if the two sets intersect. Tichy notes one inefficiency: reference sets do not
shrink after a suppressed compilation, so they slowly go stale on the safe side.

**Shao and Appel, "Smartest Recompilation" (POPL 1993) — READ (introduction and part of the algorithm).** The compiler
infers, for each ML module, the weakest assumptions about its imports under which it compiles. At link time the assumptions
are checked. A unit is then never recompiled unless its own source changes. This works for typing. It is the
opposite of specialization, where the compiled code depends on the importer by design.

**Adams, Tichy and Weinert, "The Cost of Selective Recompilation and Environment Processing" — READ (abstract and parts).**
The authors studied three years of history of one industrial system (161 units and 63,000 lines in its last
configuration). Comparing compiler output (early cutoff at interface level) saved about 25 % of compilation work, smart
recompilation 50 %, and smartest recompilation up to 80 %. They also found that a unit's environment was up to 1.9 times
the size of the unit while less than 20 % of its symbols were used, and that reading only the used symbols would cut
compiler input by about 50 %.

**For Eco.** The change set intersected with the reference set is hypothesis H2 in its oldest form. The last finding is the oldest
evidence I found for H3: reading unused input was as large a waste as redundant compilation.

### 2.5 Ryder, "Incremental Data Flow Analysis" (POPL 1983), and Marlowe and Ryder (POPL 1990)

**Ryder 1983 — READ (parts).** The algorithms update interval analysis: recompute only the changed coefficients of the linear
equations, then only the affected solutions. The nodes that can be affected are identified in advance from the program's
structure. The follow-up by Ryder and Paull (TOPLAS 1988) I know only from its abstract, and Marlowe and Ryder's hybrid
algorithm only from a search summary: it combines elimination between regions with iteration inside them. Its unit of rework
is therefore a region of the graph, which agrees with the component-by-component rule of section 4.

### 2.6 Chambers, Dean and Grove, selective recompilation in Vortex (technical report 1994; ICSE 1995) — READ (the 1994 report)

- **Mechanism.** One dependency graph links source facts, internal nodes and compiled code. The compiler records edges
  automatically: anything it asks for becomes a dependency of the node it is working on. **Filtering nodes** recompute a
  value and stop propagation if it is unchanged. **Factoring nodes** replace complete bipartite sets of edges by one node.
- **Affected set.** Propagation starts at the changed sources and uses a priority queue in topological order, so
  each affected node is visited once. The cost is proportional to the nodes visited, times a logarithm, not to the graph.
- **Equal to a clean build?** The dependencies cover whatever the compiler asked, so a changed answer triggers
  recompilation in either direction. The report does not test equality of output.
- **Numbers.** Over 86 compilations of a 40,000-line Cecil program, the method recompiled 189,662 lines, against 399,055 for a
  SELF-like scheme, 1,328,766 with a header per class and 1,432,492 with a header per file. The graph had 81,270 nodes and 258,846 edges; factoring cut
  the edges to 206,548. The report gives **no running time** for the bookkeeping.
- **For Eco.** This is the best published template for S15c done forward. Its graph is about the size of Eco's.

### 2.7 Doeraene and Schlatter, "Parallel Incremental Whole-Program Optimizations for Scala.js" (OOPSLA 2016) — READ

This is the closest published analogue to Eco's inline and global optimization phases.

- **Mechanism.** The optimizer of a method may look at the rest of the program only through a fixed set of *knowledge
  queries*, such as "what are the possible targets of this call?". Its result is a function of the method body and
  the answers. Each query is logged with the method that asked it.
- **What is cached.** Optimized methods and the query log, in the memory of a long-running build tool.
- **Affected set.** The linker compares the old and new program structurally, derives the program changes, maps
  these to the queries whose answers may have changed, and invalidates the methods that asked them. The mapping from
  changes to queries is written by hand. The impacted queries are computed, not stored as intermediate graph nodes.
- **Shrinking.** Not a special case, because no fixpoint is kept.
- **Equal to a clean build?** That is the design's intent, since the result is a function of its inputs, and it finds new
  opportunities as well as broken ones.
- **Numbers.** With 4,974 methods, a batch run took 246 ms and incremental runs 8 to 25 ms (10 to 31 times faster), reoptimizing 1 to 17
  methods. On six real code bases the median batch time was 0.17 to 4.43 s and the median incremental time 10.5 to
  92.9 ms, 8 to 67 times faster.
- **Stated limit.** A method's optimization may not depend on the *result* of optimizing another method, and
  analyses based on whole-program flow are excluded.
- **For Eco.** The query interface is the cure for incomplete read sets, which S15c met as missing inliner copies. The
  limit is important: Eco's inliner and lambda sets do use results from other functions, so those
  need either stratification (section 4.4) or an ordered propagation as in Vortex. The batch run was also only seconds long and
  never had to load its state from disk.

### 2.8 LLVM ThinLTO — READ (developers' blog 2016, slides 2016, current `LTO.cpp`); CGO 2017 paper NOT OPENED

- **Mechanism.** Each module is compiled to bitcode with a summary. A serial "thin link" reads only the summaries,
  decides imports, exports, liveness and linkage, and hands each module its part. The module back ends then run in parallel.
- **What is cached.** Object code per module.
- **Affected set.** The thin link is **redone in full** on any change. A module's back end is skipped if its key matches.
  `computeLTOCacheKey` hashes the configuration, the module's own hash, the sorted exports, the *whole-module* hash of every
  module it imports from, the imported names and kinds, and the resolved linkage, liveness, read-only and similar
  decisions for the symbols it defines or refers to.
- **Shrinking.** No issue, since every global decision is recomputed.
- **Equal to a clean build?** Yes by construction, if the key is complete.
- **Overhead.** The module hash is made at compile time and stored in the bitcode, so the link never reads program code
  to make a key. The key is coarse: any change in an imported module invalidates the importer. The blog's
  numbers are in chart images, so I quote none.
- **For Eco.** Eco's thin-link design already follows this. Two details are worth copying: the hash is stored next to
  the module by whoever wrote it, and the key contains *decisions* restricted to the symbols the module uses.

### 2.9 GCC WHOPR and incremental link-time optimization (GCC 15) — READ (transcript of a FOSDEM 2025 talk by Michal Jireš, automatic captions)

- **Mechanism.** The whole-program analysis stays serial and complete. It splits the program into partitions, and
  the compiled partitions are cached by content.
- **What the work consisted of.** Most of it was removing needless differences between partitions. Global counters and line
  numbers were replaced by values that keep only the property needed. Information that was propagated into a partition but not
  used there was deleted.
- **Numbers.** In one example about 5 of 128 partitions were recompiled; with some debug information nearly all were. The
  captions garble the timings, so I do not quote them. The slides and the underlying thesis were not reachable. A review
  message by Jan Hubička from 2024 says the analysis itself will also need speeding up (READ, search).
- **For Eco.** This is the same lesson as Eco's stable-id series. Its second half, *delete what the partition receives but does
  not use*, applies to the slice step: a smaller slice is cheaper to hash and changes less often.

### 2.10 Microsoft incremental link-time code generation — READ (product blog; most of patent US 10,409,574 B2); CGO 2017 paper NOT OPENED

- **Mechanism.** A checksum per function finds changed functions. A dependence graph from the previous build links function to
  function and variable to function. It holds an edge **only if the dependency really affected the code**: a callee too
  large to inline gives no edge.
- **What is cached.** Machine code per function, in the previous object file, plus the graph in a side file.
- **Affected set.** Everything reachable from the changed functions in the previous graph. A second checksum after inlining stops
  propagation where the inlined body is unchanged.
- **Equal to a clean build?** No. The blog reports a code-quality loss under 0.5 %, so decisions differ.
- **Numbers.** Up to 4 times faster for trivial edits and about 3.6 times on average over 84 real check-ins to the compiler's
  own back end. A search summary of the CGO abstract says up to 7 times.
- **For Eco.** Effect-only edges and the second checksum transfer. Reusing the old build's decisions does not.

### 2.11 Rust — READ (compiler development guide; `partitioning.rs`; project goal page 2025H2)

- **Mechanism.** The compiler is a set of memoized queries. In a new session each query node is marked green if all its inputs
  are green, or if it re-runs and its 128-bit fingerprint is unchanged.
- **What is cached.** Query results and object code per codegen unit. Each source module gives **two units**: a "stable" one for
  ordinary code and a "volatile" one for monomorphized instances, because merely adding or removing a *reference* to a generic
  creates or deletes instances.
- **Affected set.** Validation goes backward from the wanted result through the stored graph.
- **Equal to a clean build?** Query results are meant to be. Codegen unit splitting itself affects the code produced.
- **Overhead.** The guide says that hashing results is a main reason why an incremental build can be slower than a plain one.
  Remedies are queries marked "no hash" or "always evaluate", and small projection queries that shield users from a
  large changing result. The dependency graph and cache cannot be updated in place and are rewritten every session, at "a few percent of
  total compile time".
- **Relink, don't rebuild.** The project goal aims to stop rebuilding all reverse dependencies when a crate's public interface
  did not change. The obstacles named are source positions in the metadata and definition ids that shift when items are added.
- **For Eco.** The stable/volatile split speaks directly to specializations of library functions whose set changes with user
  code. The "few percent" becomes serious for Eco, where loading the state file alone is 2.3 s of 18.8 s.

### 2.12 Swift — READ (repository documents on dependency analysis, compiler performance and the request evaluator)

Whole-module mode gives up incrementality altogether, according to the performance document. The file-by-file mode keeps sets of names that each file
provides and depends on, and follows a deliberately conservative rule. Provided sets change while the build runs, so
the graph is updated after every file, and interrupted builds need care. External dependencies are all or nothing. The request
evaluator records dependencies by keeping a stack of active requests. A 2016 mechanism stored a hash of LLVM's
input in the object file to skip LLVM (READ, search). I found no evidence of a finer incremental whole-module mode.
**For Eco** the useful part is negative: a mature team with the same problem chose not to combine the two modes.

### 2.13 GHC — READ (`GHC/Iface/Recomp.hs`)

- **Mechanism.** The interface file records a fingerprint per declaration. A fingerprint includes the fingerprints of all
  external names it refers to, so it covers the transitive closure. An importing module records the
  fingerprints of what it used.
- **Early cutoff.** At the interface: if the recorded fingerprints still match, the module is skipped. A blog by Tweag (READ, search)
  notes that hiding unfoldings gives more cutoffs, at the price of less inlining.
- **A warning.** The file documents bug #18733. Members of a recursive group were all given the same fingerprint, so
  a real change could go unnoticed. The cure sorts the group by name, numbers its members, hashes the group with
  those numbers, and then hashes the group's result together with each position. The note says the bug lurked for many years.
- **For Eco.** Any digest over recursive specializations or closures needs this scheme. S15c's trouble with closure numbering and
  type-variable ids in digests belongs to the same family.

### 2.14 Zig — READ (`Zcu.zig`; a design note by a core developer; project devlog 2026)

- **Mechanism.** The unit is one declaration's value or one function *instance*. Dependencies are of several kinds: source hash,
  declaration value, names in a namespace, **the absence of a name**, and an inferred error set.
- **Affected set.** Forward. Direct dependents of a change become outdated and their dependents "potentially outdated", with a
  count of unresolved inputs. A unit is analysed when its count reaches zero. If its value is unchanged its
  dependents are released.
- **Deletion.** References are stored under the unit that makes them, so re-analysing the unit replaces them. Liveness is a
  **full walk from the roots**, done on demand (`resolveReferences`). Old entries of the intern pool are not collected.
- **Numbers.** The devlog reports incremental rebuilds of the Zig compiler in 228 to 288 ms after a first build of 36 s, in a
  process that stays alive, with the self-hosted back end's new linker.
- **For Eco.** This supports the full liveness mark, storage by contributor, and recording negative facts. It does not
  show that the same is possible from disk.

### 2.15 Mercury's intermodule analysis framework — READ (developer page; it may lag behind the code)

- **Mechanism.** Analysis answers are stored per procedure and call pattern in a registry, with the status *optimal*,
  *suboptimal*, *invalid* or *fixpoint_invalid*.
- **Shrinking and growing.** When a procedure changes, its own answers become invalid, and the members of its strongly connected
  component that it uses are reset: **to top for a greatest fixpoint and to bottom for a least one**. The new answer is then
  compared with the old. If it is equal, nothing happens. If it is worse or incomparable, its users become invalid. If it is better, users
  of a greatest fixpoint are only suboptimal and may keep their code; users of a least fixpoint must be
  recomputed. The least-fixpoint case is described as not yet implemented.
- **Granularity.** Dependencies are recorded per module.
- **For Eco.** This is the clearest statement in a compiler of the rule in section 4.1. "Suboptimal" is the
  state Eco cannot allow, since it means different output.

### 2.16 Stratego's hybrid incremental compiler (Smits, Konat and Visser, 2020) — READ

Stratego is a whole-program language whose definitions merge across modules. The compiler splits modules by top-level
definition and then merges per name. The authors state the trade-off directly: with too fine a split, tracking the
dependencies costs more than it saves. A clean build rose from 93.54 s to 178.53 s (90.8 % more). Small changes were up to about 90 times faster,
and most commits took under 10 s. **For Eco** it shows both that grouping by merged *name* works and how high the
clean-build price can be.

### 2.17 Systems with little to transfer

- **MLton** has no separate compilation, by design (READ, search).
- **Roc.** In a 2023 discussion its developers call specialization the core obstacle. They propose module-local specialization
  with boxing at module boundaries in development builds, or a cache per specialization (READ, forum archive). I found no
  published mechanism or number.
- **OCaml flambda.** Cross-module inlining reads `.cmx` files. The build tool dune turns it off in its development profile to get
  faster rebuilds (READ, search). I found nothing specific to flambda2.
- **Go** puts inline bodies and escape summaries in export data and drops bodies that cannot be inlined (READ, search).
- **HP SYZYGY and SGI IPA** use a summary phase followed by a global phase (READ, search). I found nothing on incremental reuse.
- **Koka**: I did not search for it specifically and have nothing to report.

## 3. Fixpoints under change: the systems

### 3.1 Goblint — READ (Erhard et al., "Interactive Abstract Interpretation", arXiv 2209.10445; solver `td3.ml`)

- **Mechanism.** A top-down solver stores a value per unknown, the set of stable unknowns, and who influenced whom. An edit
  *destabilizes* the changed function and, transitively, whatever it influenced. Values are kept as starting points.
- **Reluctant destabilization.** The changed function's return value is solved first, and callers are disturbed only if
  it differs. This is early cutoff.
- **Shrinking.** Flow-insensitive globals grow by joining contributions, so an old contribution would stay for ever.
  Two cures are used. **Restarting** sets the global to bottom and destabilizes *every* contributor, so that all contributions are
  made again. Full transitive restarting was rejected as too costly, and the depth can be limited. **Write-only
  globals** keep each contributor's part separately, so a changed part is just replaced and no restart is needed.
- **Equal to a clean build?** Not always. Mostly at most 5 % of program points were less precise, but two commit sequences lost
  precision on more than 60 % of points.
- **Numbers.** On zstd (183 commits, 3,000 to 5,000 s from scratch), over 80 % of commits needed less than 8 % of a full
  analysis. Incremental post-processing brought that to about 3 %, and reluctant destabilization to about 2 % for at least 75 % of commits.
- **Follow-up.** Stemmler et al. (arXiv 2504.06026) split contributions by origin and withdraw those of unreachable
  contexts, which also recovers precision.
- **For Eco.** The unions of per-specialization contributions *are* write-only globals. Storing them by
  contributor is enough, with neither restart nor counting. The post-processing result matters too: once solving was fast, the
  passes over the complete solution became the main cost, which is Eco's situation today.

### 3.2 Demanded abstract interpretation (Stein, Chang and Sridharan, PLDI 2021, arXiv 2104.01270) — READ

The computation is an explicit acyclic graph in which each loop is unrolled on demand. An edit dirties everything
downstream and rolls each affected loop back to its first iterate. The authors prove from-scratch consistency. In their tests
95 % of queries took at most 1.2 s, more than 5 times better than the next configuration. **For Eco**: restarting a
loop instead of repairing it is what buys exactness.

### 3.3 Reviser (Arzt and Bodden, ICSE 2014) — READ

Reviser treats as affected all nodes reachable from the changed ones in the new control-flow graph. It clears each once and
propagates again from the unaffected predecessors. Results equalled a full run in all tests, with about 80 % of the
time saved. There is no early cutoff inside, which explains the modest saving. The paper shows a pitfall: after clearing a
node, contributions must be collected again from **all** predecessors, also the unchanged ones.

### 3.4 CiaoPP (Garcia-Contreras, Morales and Hermenegildo, arXiv 1804.01839) — READ (parts)

The analyzer keeps one global graph between modules and one local graph per module. Additions continue from the old result.
Deletion removes everything that depended on the deleted clause. The authors call that very pessimistic and give a variant that goes
through strongly connected components and stops when a component's result is unchanged. They prove that the
results are correct, and argue the precision for finite domains. In the monolithic setting bookkeeping was negligible. In mean time per
deletion, the component strategy beat the plain one on the benchmarks I saw (for `witt` 4.5 ms against 7.1 ms, with 14.6 ms from
scratch). The maximum time was sometimes *higher* than from scratch.

### 3.5 IncA: DRed_L and Laddder — READ

**DRed_L** (Szabó et al., OOPSLA 2018) extends delete-and-rederive to lattices. It over-deletes whatever depended on a removed
or decreased value, re-derives from support counts, and then grows again. Increases skip the deletion.
The result is proved equal to a run from scratch. Updates take milliseconds *within* procedures. Memory was 0.67 to 5 GB.

**Laddder** (Szabó, Erdweg and Bergmann, PLDI 2021) exists because DRed_L failed on whole-program points-to analysis:
deleting one assignment took up to 22 s and 9 s on average, where the initial analysis took about 35 s. Laddder gives each
derivation the iteration at which it held, as differential dataflow does. The introduction says virtually all changes take under
10 ms; the evaluation says the vast majority take under 100 ms, and for points-to 99 % take under 1 s with a few outliers up to
50 s. Memory was 3.7 to 8.7 GB for points-to. Before building it, the authors first checked that typical changes had a small *impact* on the result.

**For Eco**: over-deletion in a recursive whole-program problem can cost a good part of a full run, and the cure needs
gigabytes of live state.

### 3.6 Incremental Datalog — READ (Motik, Nenov, Piro and Horrocks, AIJ 2019; Hu, Motik and Horrocks, arXiv 1711.03987)

- **Counting** stores how many derivations each fact has. For recursive rules plain counts are wrong, because
  facts in a cycle support each other. **DRed** over-deletes and re-derives. **FBF** looks for another proof before deleting.
- **The key finding.** Counting made the fewest derivations and was still far slower on small updates. In one
  test it took 11.98 s where the other two took 0.02 s. The reason given is that it must rebuild the per-iteration sets, a cost that depends
  "on the size of materialisation, rather than the size of the update". **This is S15c's failure in another field.**
- Keeping the counters was cheap in itself. The 2018 paper calls its cost negligible, and combines counts for
  non-recursive support with another method for the recursive part.
- Every algorithm loses to a full run once the update is large enough.

### 3.7 Differential dataflow (CIDR 2013) and DBSP (arXiv 2203.16684) — READ (parts)

Both compute on differences. In DBSP, linear operators need no state; joins do work proportional to the change but must
store both sides, indexed; removing duplicates is the operator with an important memory cost. Differential dataflow keeps
all input differences indexed in memory. It updated the connected components of a Twitter mention graph for one second of input in 24.4 ms,
and remarks that even this was dominated by overhead per iteration.

A recent paper by Yang, Chajed and Reps ("Fixing the Fixpoint", arXiv 2610.00530, 2026; READ, introduction) shows that the
usual stopping test, "the first empty change", is **unsound** for incremental recursion. An
implementation must wait for its *internal state* to be stable. The proofs are checked in Lean. **For Eco**: a loop that
propagates changes must stop when the worklist is empty, not when one round changed nothing visible.

## 4. Fixpoints under change: the theory

### 4.1 Which starting points are allowed

Cousot's report RR 88 (1977), Theorem 2.3.1, says the following (READ, scanned pages 2 and 7). Let F be a monotone operator on a complete
lattice. Take any *asynchronous* iteration, in which components are updated in any order, from possibly old values, with no component
abandoned for ever. If it starts from a D with D ⊑ F(D), it becomes stationary, and its limit is the least
fixpoint of F **that lies above D**.

So a starting point D gives the new least fixpoint of the edited system F′ exactly if (a) D ⊑ F′(D), and (b) D lies below the new
least fixpoint. Three consequences follow (ARGUED; the argument is short enough to check here).

**Growth.** Let D be the old least fixpoint and let F ⊑ F′ everywhere. Then D = F(D) ⊑ F′(D), which is (a). Also the old least
fixpoint lies below the new one, which is (b). Continuing from the old solution is exact.

**Shrinkage.** If some equation became smaller, D may violate (a) or (b). It can even satisfy (a) and still be wrong: two
specializations that demand only each other are a fixpoint above the least one. This is why rechecking the equations is
not enough. Eco has 1,794 such specializations (READ, `m7-incremental-reachability-design.md:172`).

**Restart by component.** Process the strongly connected components of the *new* dependency graph in topological order, so that a
component's outside inputs are final when it is reached.

1. If no equation in the component changed and its outside inputs equal the old ones, keep the old values. They are the least
   solution of an unchanged subsystem.
2. If equations and inputs only grew, continue from the old values. This is the growth case applied to one component.
3. Otherwise set the whole component to bottom and iterate.

In each case (a) and (b) hold for the subsystem, so the result is exact. Case 1 is early cutoff. The cost is
proportional to the components reached, provided that they are found by propagation and not by a scan. Mercury, CiaoPP and
demanded abstract interpretation all use a form of this rule.

**This refines H5.** The test is not whether the *program* grew. It is whether each equation and input moved upward *in that
decision's lattice*. For a greatest fixpoint the safe direction is reversed. An edit that adds code can therefore shrink
a decision, for example when a new use forces boxing in an analysis that assumes "unboxed" until shown otherwise.

### 4.2 Chaotic iteration (Cousot and Cousot, POPL 1977; Bourdoncle 1993)

The 1977 paper is a scan of which I viewed one page, so for the convergence statement I rely on RR 88. Bourdoncle's paper I could not open.
Descriptions in Kim, Venet and Thakur (arXiv 1909.05951, "Deterministic Parallel Fixpoint Computation") and in the search results
agree that it orders iteration by a hierarchical decomposition into nested components. That improves speed and the
placement of widening. With monotone equations of finite height and no widening, the order does not affect the result (this follows from RR 88).

### 4.3 What breaks the theorem

- **Widening, or any rule that depends on history.** The result then depends on the order.
- **Non-monotone decisions.** Inlining under a size budget is one: inlining more in one place can prevent it in another. Geser et
  al. (1996) give conditions for non-monotone fixpoints with fair strategies (READ, abstract only), but I
  could not read them.
- **Identity by order of discovery.** The solution is the same but its *names* differ. GCC and Rust both report this as a main obstacle.

### 4.4 Stratification

The standard answer to non-monotone decisions, from Datalog, is to split them into layers. Within a layer the equations are
monotone; between layers everything is finished before it is used. A decision that cannot be made monotone becomes a layer
computed by a deterministic function in a fixed order. It then takes part in early cutoff as a unit but never in
continuation from an old solution (ARGUED). An inliner that processes components bottom-up has this shape.

## 5. General frameworks

- **Build Systems à la Carte** (Mokhov, Mitchell and Peyton Jones, ICFP 2018; JFP 2020) — READ. A *verifying trace* stores hashes
  of a task's direct inputs, and checking walks all transitive dependencies. A *deep constructive trace* stores
  the result under the hashes of the **terminal** inputs only. It needs one lookup and no walk, but it requires deterministic tasks and
  loses early cutoff. A *step trace* compares two small counters instead of hashing. H1 is a deep constructive trace for the
  whole global phase.
- **Shake** (Mitchell, ICFP 2012) — READ. A build with nothing to do took 0.04 to 0.10 s against 0.54 s for `ghc --make`, because Shake reads one
  file of its own. Writing the database was up to 75 % of a quick build.
- **Bazel's Skyframe** — READ (documentation). After a build, everything that depends on a changed file is invalidated from the
  bottom up. If a rebuilt node has its old value, its dependents are "resurrected". The remaining cost with no
  change is a file status call per input.
- **Pluto and its successor** (Konat, Erdweg and Visser, "Scalable Incremental Building with Dynamic Task Dependencies", ASE 2018) —
  READ. This is the cleanest before-and-after experiment on S15c's problem. Checking top-down visited the whole graph
  and cost 3.3 s with nothing changed. The new algorithm starts at the changed files and schedules only affected tasks. With nothing changed it
  finished in under a millisecond. One small edit went from 9.1 s to 0.005 s, and editor changes were 1,016 % faster. A large
  change gained only 11 %. One case was 61 % **slower**, because it ran a task that was no longer needed. If
  more than half of the sources changed, it falls back to the top-down build.
- **Self-adjusting computation** (Acar et al., TOPLAS 2009) — READ. Tracing every operation made a first run 1.9 to 29 times
  slower, least where the traced steps were large. Updates were 100 to 10,000 times faster.
- **Adapton** (PLDI 2014) and **Nominal Adapton** (OOPSLA 2015, arXiv 1503.07792) — READ. Without stable names, small changes shift the identity of
  everything after them, and incremental runs can be slower than recomputing. Explicit names cure this; on one benchmark the
  ratio went from 0.08 to 1.02. Coarser chunks reduce space greatly.
- **Salsa's durability levels** (rust-analyzer blog, 2023) — READ. Checking that queries over the standard library were still
  valid cost about 300 ms per keystroke, though nothing had changed. The cure is a version number per durability
  level: if no input of high durability changed, everything built only from such inputs is accepted with one integer comparison.

## 6. (c) What the literature says about our negative result

S15c's bookkeeping was about 25 s, to save at most 9.5 s of work. The plan's own diagnosis is that each step goes over the
whole program in every round (READ, `...05-skip-global-phase.md:1845-1850`). The following table shows the same failure elsewhere.

| Source | The bookkeeping that was too dear | What was done |
|---|---|---|
| Scala.js 2016 | Warns that deciding what to redo can take longer than redoing everything | Derive invalidation from program changes; few query kinds |
| Datalog counting (AIJ 2019) | 11.98 s against 0.02 s; cost followed the stored state, not the update | Methods that touch only affected facts; counts only for non-recursive support |
| Pluto (ASE 2018) | 3.3 s to check an unchanged graph | Bottom-up from changed files: under 1 ms |
| Salsa (2023) | About 300 ms per edit to validate unchanged library queries | One version number per durability level |
| Rust | Hashing every result; rewriting the graph each session | Unhashed queries, projections; the rewriting remains |
| Self-adjusting computation, Adapton | 1.9 to 29 times dearer first run; reuse lost through unstable identity | Coarser units; stable names |
| Stratego 2020 | Clean build 90.8 % slower | Accepted; units chosen coarse enough |
| Goblint | Post-processing the whole solution dominated once solving was fast | Incremental post-processing |

The cures fall into five rules (ARGUED as a synthesis).

1. **Start from the change.** The set of changed facts must be an *output* of rebuilding the changed units, not the result of
   comparing all facts.
2. **An unchanged thing must cost nothing individually.** One stamp must cover a whole module or a whole library.
3. **Record while you compute, store where it is made.** ThinLTO stores a module's hash with the module. S15c made digests for every spec, which cost
   14.4 s of a clean build (READ, same file, line 1857).
4. **Update stored state, do not rewrite it.** Shake and Rust show that writing can become the main cost of a small build.
5. **Have a way out, and take it early.** Above some share of changes, do the full computation. The decision must come from the list
   of changes, before the work is spent. S15c's build after `nl-e5` discovered late that more than half of the nodes were needed, fell back, and took 79 s
   in all (READ, same file, lines 1847-1848).

One caution applies. Pluto and Salsa keep their graph in memory. Eco starts a new process and must *load* before it
can propagate. No source I read shows forward propagation from a cold start at Eco's size with sub-second cost. This is the
largest gap between the literature and what Eco needs.

## 7. What this means for Eco

### 7.1 The hypotheses

| | Verdict | Evidence and correction |
|---|---|---|
| **H1** program-level cutoff | **Supported.** | Deep constructive traces; Shake; Pluto's no-change case. It helps only that case. The stamp must cover compiler version, flags and every input, and must be taken from the *output* of the type checker, so that a comment edit also hits. |
| **H2** forward from changed facts | **Supported, with three conditions.** | Vortex, Pluto, Zig, Tichy. (1) The index must be readable in part, or loading it replaces the cost it saves. (2) It must hold *absent* facts, as Zig's does. (3) It must itself be updated in place, grouped by reader. |
| **H3** shards with random access | **Supported, indirectly.** | Adams et al.; Salsa; ThinLTO's stored hashes. No source measures an on-disk store of this kind for a compiler. Specializations need the volatile/stable split, or a user edit will dirty library shards. |
| **H4** fixpoints and unions over contributions | **Supported in part.** | Full liveness: Zig and ThinLTO agree. Unions by contributor: Goblint's write-only globals. Support counts are right only where support is not recursive. For small unions a full re-solve is simpler. Inlining under a budget is not a fixpoint of this kind. |
| **H5** growth safe, shrinkage not | **Correct but too coarse.** | Section 4.1: judge direction per decision and per component, in that decision's own lattice. Restarting a component is simpler than counting or delete-and-rederive. |

### 7.2 (a) Transferable techniques, ranked

The figures in brackets are the phase costs from the baseline (READ, lines 224-268). They are **ceilings** on what a technique can save, not
forecasts.

1. **A stamp for the whole global phase, over what the type checker produced.** Target: the 18.8 s build with nothing changed.
   Source: deep constructive traces. Low risk, since the previous output is reused unchanged. It does nothing for real edits.
2. **Stored stamps per module and per durability level.** Target: loading the state file (2.3 s), hashing 45,580 slices of which a
   median of 2 change (2.0 s), and loading typed graphs (0.83 s). Source: Salsa and ThinLTO. If no input of the
   packages' group changed, none of their data is read or hashed. Everything below depends on this.
3. **Change-driven propagation with filtering.** Target: S15c's 25 s, and after it the inline (0.79 s) and global
   optimization (2.8 s) phases. Source: Vortex, Pluto, Scala.js. Rebuild the changed specs, compare the facts *they* produce, look
   up the readers of facts that differ, and continue through a priority queue in component order. Fall back to
   the full pass above a threshold. Pluto used half the sources; Eco would have to measure its own.
4. **Contributions stored by contributor, with a partial union per module.** Target: contributions (1.0 s), part of
   merge, prune and naming (1.8 s) and of representation (2.0 s). Source: Goblint. An edit replaces the partial
   unions of the touched modules, and the total is merged from partials. This deletes correctly without counts. The
   total then shows directly which entries changed; for 6 of 15 measured edits none does (READ, `...05-skip-global-phase.md:1668-1676`),
   and 7 more only add 1 to 5 closures. The S15 plan proposed the other form, a union in which each entry carries the number of specs that add it. That
   is also exact here, because liveness is settled first and the counted support is therefore not recursive (ARGUED; it matches the
   Datalog results in 3.6). Partial unions need no exact subtraction, so they are harder to corrupt; counts make a smaller file.
5. **One query interface through which a pass may read the rest of the program.** Target: correctness, namely S15c's missing
   inliner copies. Source: Scala.js, Vortex, Zig. Reads are logged automatically and include "no such thing". This costs time
   in every build, so it should record per spec and module, not per operation.
6. **Full solves on compact integer input.** Target: liveness and the settles. Source: ThinLTO, GCC, Zig. Eco's
   own measurements agree: a mark takes 6 ms (in Python, on a proxy graph) and thin-link solves 10 to 40 ms (READ, `m7...:23-24`,
   `10-thin-link-design.md:18`). Making these incremental would be wasted effort. Making their *input* cheap to load is not.
7. **Restart by component for recursive decisions too large to re-solve.** Target: the mono work loop (1.3 s) and any
   lambda-set or representation decision for which item 6 is too slow. Source: RR 88, Mercury, CiaoPP.
8. **Slices reduced to what the unit uses.** Target: slices (2.0 s) and needless rebuilds after edits such as `x12-e4` (45.1 s, 172
   units). Source: GCC's removal of unused propagated data; Microsoft's effect-only edges; Rust's projections.
9. **Separate units for volatile specializations.** Target: units rebuilt because the set of specializations of a shared function changed.
   Source: Rust. I do not know how often this happens in Eco; count it first.
10. **Digests of recursive groups done as in GHC.** Target: correctness of all of the above. It costs nothing extra if done from the start.

Items 1 and 2 attack the fixed cost, which is nearly all of the time. Items 3 to 5 cannot pay before item 2 exists: that is
the lesson of S15c.

### 7.3 (b) Techniques that look attractive and do not fit

- **One-directional recompilation tests (Cooper et al.) and "suboptimal" results (Mercury).** They keep correct but
  different code. Eco requires identical bytes.
- **Reusing the previous build's decisions (Microsoft) or accumulated values (Goblint without restart).** The result then depends on the
  history of edits. Goblint measured the drift.
- **Fine-grained tracing (self-adjusting computation, Adapton, Salsa for every spec).** The overhead per step is
  largest when steps are small, and the trace must be loaded at each start.
- **Differential dataflow, DBSP or Laddder for the whole phase.** They need gigabytes of indexed state in memory. As a *design pattern* for one
  union they are fine.
- **Counting or delete-and-rederive for liveness.** Plain counts are wrong on cycles, over-deletion can approach a full run, and the
  full mark is already cheap.
- **Red-green validation over all nodes (Rust).** It visits the unchanged part of the graph, which is S15c again.
- **Boxing at module boundaries (Roc), or switching off cross-module work (dune's development profile).** This would work, but it is a
  different output. It could only be a separate development mode.
- **A resident server alone.** Zig, Scala.js and Salsa rely on one, but Eco's experiment reloaded the typed program in 0.55 s, so
  staying resident did not help by itself (READ, `exp-x8-server-prototype.md:23,70`). It would remove load costs only
  after propagation is change-driven.

### 7.4 What the literature does not settle

1. Whether change-driven propagation pays from a cold start with state on disk. The deciding number is the cost of opening the
   store and reading one module's facts and one index entry.
2. How far a typical edit reaches in Eco's *decisions*. Laddder's authors measured this before building. Eco has it for the
   unions, for 15 edits, but as far as I found not for inlining across rounds.
3. Whether every one of Eco's whole-program decisions is monotone in some lattice. The answer decides which can use section 4.1 and which must be a
   deterministic layer.
4. How the clean build is affected. Reported overheads run from negligible (Datalog counters, CiaoPP) to 90.8 % (Stratego).

## 8. Sources

### 8.1 Opened

| Source | Address |
|---|---|
| Cooper, Kennedy, Torczon 1986 | https://grosskurth.ca/bib/1986/cooper.pdf |
| Tichy 1986 | https://grosskurth.ca/bib/1986/tichy.pdf |
| Shao, Appel 1993 | https://grosskurth.ca/bib/1993/shao.pdf |
| Adams, Tichy, Weinert | https://www.cs.tufts.edu/~nr/cs257/archive/walter-tichy/p3-adams.pdf |
| Ryder 1983 | https://static.aminer.org/pdf/20170130/pdfs/popl/gxlkpwmd48obsy1kiwhrbu0tjanmys2q.pdf |
| Chambers, Dean, Grove 1994 | https://grosskurth.ca/bib/1994/chambers.pdf |
| Doeraene, Schlatter 2016 | https://lampwww.epfl.ch/~doeraene/publications/oopsla16-incremental-optimizer.pdf |
| ThinLTO blog 2016; slides 2016 | https://blog.llvm.org/2016/06/thinlto-scalable-and-incremental-lto.html ; https://llvm.org/devmtg/2016-11/Slides/Amini-Johnson-ThinLTO.pdf |
| LLVM `LTO.cpp` | https://raw.githubusercontent.com/llvm/llvm-project/main/llvm/lib/LTO/LTO.cpp |
| GCC incremental LTO, talk captions | https://ftp.fau.de/fosdem/2025/k3201/fosdem-2025-5378-incremental-lto-in-gcc.vtt |
| Microsoft blog; patent | https://devblogs.microsoft.com/cppblog/speeding-up-the-incremental-developer-build-scenario/ ; US 10,409,574 B2 (Google Patents) |
| Rust guide | https://rustc-dev-guide.rust-lang.org/queries/incremental-compilation-in-detail.html |
| Rust `partitioning.rs`; project goal | https://raw.githubusercontent.com/rust-lang/rust/HEAD/compiler/rustc_monomorphize/src/partitioning.rs ; https://goals.rust-lang.org/2025h2/relink-dont-rebuild.html |
| Swift documents | https://github.com/swiftlang/swift/tree/main/docs (DependencyAnalysis, CompilerPerformance, RequestEvaluator) |
| GHC `Recomp.hs` | https://gitlab.haskell.org/ghc/ghc/-/raw/master/compiler/GHC/Iface/Recomp.hs |
| Zig `Zcu.zig`; devlog | https://raw.githubusercontent.com/ziglang/zig/master/src/Zcu.zig ; https://ziglang.org/devlog/2026/ |
| Mercury analysis framework | https://mercurylang.org/development/developers/analysis.html |
| Smits, Konat, Visser 2020 | https://arxiv.org/abs/2002.06183 |
| Roc discussion 2023 | https://roc-lang.github.io/zulip-export/stream/304641-ideas/topic/Separate.20.2B.20Incremental.20Compilation.html |
| Goblint; follow-up; solver | https://arxiv.org/abs/2209.10445 ; https://arxiv.org/abs/2504.06026 ; https://raw.githubusercontent.com/goblint/analyzer/master/src/solver/td3.ml |
| Stein, Chang, Sridharan 2021 | https://arxiv.org/abs/2104.01270 |
| Arzt, Bodden 2014 (Reviser) | https://www.bodden.de/pubs/ab14reviser.pdf |
| Garcia-Contreras et al. (CiaoPP) | https://arxiv.org/abs/1804.01839 |
| Szabó et al. 2018; 2021 | https://dl.acm.org/doi/10.1145/3276509 (read from the KIT repository) ; https://www.pl.informatik.uni-mainz.de/files/2021/04/inca-whole-program.pdf |
| Motik et al. 2019; Hu et al. | https://www.cs.ox.ac.uk/boris.motik/pubs/mnph19maintenance-revisited.pdf ; https://arxiv.org/abs/1711.03987 |
| McSherry et al. 2013; Budiu et al. | https://www.cidrdb.org/cidr2013/Papers/CIDR13_Paper111.pdf ; https://arxiv.org/abs/2203.16684 |
| Yang, Chajed, Reps 2026 | https://arxiv.org/abs/2610.00530 |
| Cousot 1977, RR 88 (scan) | https://cs.nyu.edu/~pmc309/publications.www/Cousot-IMAG-RR88-Sep-1977.pdf |
| Cousot, Cousot 1977 (scan, one page viewed) | https://www.di.ens.fr/~cousot/publications.www/CousotCousot-POPL-77-ACM-p238--252-1977.pdf |
| Kim, Venet, Thakur | https://arxiv.org/abs/1909.05951 |
| Build Systems à la Carte | https://www.microsoft.com/en-us/research/uploads/prod/2018/03/build-systems.pdf ; journal version JFP 30, e11 |
| Mitchell 2012 (Shake) | https://ndmitchell.com/downloads/paper-shake_before_building-10_sep_2012.pdf |
| Konat, Erdweg, Visser 2018 | https://publikationen.bibliothek.kit.edu/1000188589/172910614 |
| Bazel Skyframe | https://bazel.build/reference/skyframe |
| Acar et al. 2009 | https://www.cs.cmu.edu/~guyb/papers/ABBHT09.pdf |
| Adapton; Nominal Adapton | https://www.cs.umd.edu/~hammer/adapton/adapton-pldi2014.pdf ; https://arxiv.org/abs/1503.07792 |
| Salsa durability | https://rust-analyzer.github.io/blog/2023/07/24/durable-incrementality.html |

### 8.2 Not opened, or seen only as an abstract or search summary

| Source | What happened |
|---|---|
| Burke, Torczon 1993 | Access refused; second-hand only |
| Pollock, Soffa 1992 | Abstract only |
| Ryder, Paull 1988; Marlowe, Ryder 1990 | Abstract or search summary only |
| ThinLTO, CGO 2017; Microsoft, CGO 2017 | Access refused; blog, slides, code and patent used instead |
| GCC talk slides and thesis | Not reachable |
| Bourdoncle 1993 | Not reachable; described from later papers |
| Geser et al. 1996 | Abstract only |
| Infer's incremental mode | A search found only that analysis is compositional, hence incremental by nature; I did not learn how summaries are invalidated |
| HP SYZYGY, SGI IPA, flambda, MLton, Go linker, Tweag on GHC | Search summaries only |
| Incremental tabulation as a topic of its own; Buck2 | Nothing useful found |

The downloaded papers and extracted text are under `/tmp/ic/literature/pdf` and `/tmp/ic/literature/txt`. Two extracted files are
misnamed: `marlowe90` is Ryder 1983, and `kit2025` is Szabó et al. 2018. `infer-inc` is an unrelated mathematics paper and was not used.
