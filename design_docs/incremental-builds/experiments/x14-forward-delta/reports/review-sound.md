# Is the design of `/tmp/ic/DESIGN.md` sound?

Track `review-sound`, 2026-12-27. Source: `/work/compiler/src`, read only; paths below are relative to `Compiler/` there.
Compiler: `/tmp/ic/bin/eco-cur`.

Marks: **PROVED** (I built it and compared outputs), **READ** (source, file:line), **SUSPECTED** (reasoned, not shown).

## 1. Verdict

**The principle survives; the build of section 5.2, as written, does not.** "Finish the change set of a stage, reuse a decision only if its
inputs are equal" is a correct rule, and I found no stage that reads a later one's result. But a build that follows 5.2 step by
step writes wrong bytes on small ordinary edits, because:

1. Step 1 takes the changed facts from the *changed modules*. Facts of unchanged modules change too (2.1).
2. The list of decisions lacks at least two whose keys are nowhere in the document (2.2, 2.3).
3. Step 4 marks and searches for cycles once, on the wrong graph for the later use (2.4, 3.1).
4. Assumption A11 is false in Eco: a clean build can fail because of code that is not live (2.5).

All four can be repaired without giving up the design. The first matters most, because the evidence offered for completeness could not
have shown it.

**What "PROVED" means here.** I did not have an implementation of the design to run. Each experiment shows with today's compiler that a
piece of code changes although nothing that the design watches for it changed. That an implementation would then be wrong follows from
reading 5.2, not from running it. Today's compiler handled every case correctly: warm and clean outputs were byte-identical in all
seven edits that build.

## 2. PROVED

Programs and edits are in `cases_def.py`; `python3 h.py [case]` builds base, warm edit and clean edit; `results.txt` holds the
output of all cases; `bash fdiff.sh CASE REGEX` shows the changed functions as MLIR. In every case the output changes against the base.

### 2.1 Changed facts do not come only from changed modules (most serious)

5.2 step 1 says "Changed modules give changed program facts", and step 3 opens the units that read one. Two whole-program steps run
before those facts exist: the pre-mono passes and signature inference. The document has no stage for either.

**Case `alias`.** `B.f = C.g1` becomes `B.f = C.g2`. `A` calls `B.f`. Only B is edited and compiled; `A.ecot` is unchanged.

- Before the edit, `A.results` calls `@C_g1_$_…`; after it, `@C_g2_$_…`.
- The alias pass has already replaced `B.f` in A's body (`PreMono/AliasForward.elm:214`, `:266`). So `B.f` has no spec, and what
  A's spec refers to is `C.g1`, whose facts did not change. The one changed fact, the body of `B.f`, has **no reader** in an index built from specs.
- Following 5.2, nothing is translated again and the old bundle is kept. The program computes a sum where it should compute a product.

**Case `eta`.** Only the body of `C.mk` is edited: it grows past the eta threshold. `B.g x = C.mk x x` was given an extra parameter before
the edit and is not after it (`PreMono/EtaExpand.elm:284`, `:1594`). B is not compiled and `B.ecot` is unchanged, yet the interface, signature
and static hash of `B.g` all change, and `A.results` in a third module is translated again.
The fact read is the *size class of a callee's body*, which 5.2 does not list.

**Case `sig`.** Only `C.pick` is edited; its lambda-set signature changes. `B.wrap`, in an unedited module, passes the result on, so its own signature
changes, and `A.results` is translated again although it does not name `C.pick`. Signature changes run through any number of unedited modules.

**Why the evidence did not show this.** The replay engine takes as its input *every* program fact that differs between two dumps
(`/tmp/ic/scale/engine/engine.cpp:117`), and those dumps come from full builds that ran both steps on the whole program. So "misses nothing" begins after
the gap. The scale report says that computing "the program facts of the edited modules" was not covered; it does not say that facts of *unedited* modules
change too. The design does say (section 1, point 5) that completeness of the recorded dependencies is not shown. But the shadow mode meant
to test it would miss this as well, if it takes its input from a comparison of all program facts.

**Repair.** Add a stage 0 with its own recorded reads: per definition, the globals named *in the source before forwarding*, with their alias target,
two arities and size class, and the signatures read. Run it in import order until no fact changes. Today's `Monomorphize/Solver/DefFacts.elm` already
does this per module: its entry for A lists both `B.f` and `C.g1` as foreign names. Today the pre-mono passes cost about 0.35 s and the signature phase 0.13 s (figures of the scale and trace reports). Stage 4 ("load on demand") must keep it.

### 2.2 The election among kernel forwarders

A *forwarder* is a spec that only passes its parameters to a kernel function. When a call or callback is known to be a kernel function, the compiler
uses the matching forwarder with the least symbol **in the whole program** (`MonoOpt/AbiCloning.elm:993`, `:1161`, `:1996`, `:3466`).

**Case `forwarder`.** `AaUp.up` is edited so that its body becomes just `Char.toUpper c`. `Mid.conv` is not edited, does not name `AaUp`, and is not translated
again. Its code changes from `eco.string.map … {callee = @Char_toUpper_$_…}` to `{callee = @AaUp_up_$_…}`.

The rule table has a row for elections, but the document names no such decision and no index for it. It needs
(kernel, layout) -> forwarders, and the same key -> the calls and callbacks that asked, including the `List` functions of `listCallbackStamps`.
The passes report has it (N8) and the replay engine records it; it was lost on the way into section 5.3.

### 2.3 The names of hoisted constants depend on each other

Equal constant data is hoisted into one definition named by its content. If two hoists have the same content text but do not compare equal, for
instance because an open type variable has another number, each gets a rank: `_0`, `_1`, in the order of their owners' symbols (`MonoOpt/CafHoist.elm:658`).

**Case `hoist`.** `Aaa.a` is edited to contain `[ ( 1, [] ), ( 2, [] ), ( 3, [] ) ]`, which `Zed.z` already has. `Zed` is not edited and not translated
again. Its code changes from `@CafHoist_hoist_$_266586840006899` to `@CafHoist_hoist_$_266586840006899_1`.

Two consequences:

- The row "union over specs: no count went from or to zero" gives the wrong answer here if the key is the content: its count goes from 1 to 2.
  What matters is the number of *different* payloads and the order of their owners.
- Whether two payloads are different is decided by comparing raw type variable numbers. That conflicts with A3 ("stored facts hold no run-local number"): the
  store cannot keep what the decision needs. Fixing the comparison in the compiler first is the simpler way.

### 2.4 Liveness after inlining is a second mark, on other edges

5.2 has one mark, in step 4, on the graph of spec references, before the stages. The compiler prunes again after inlining, on references collected from the
rewritten bodies (`Monomorphize/Prune.elm:148`).

**Case `mark2`.** A replaces `List.map (B.bump n)` by `List.map (\y -> B.bump n y)`. B is not edited. `B.bump` is still referred to before inlining, so the
mark of step 4 keeps it. After inlining nothing refers to it: the clean build drops it and B's unit changes. An implementation of step 4 alone keeps the function.

The toy has this stage and the scale engine does two marks. The document should say so, and the store must hold the edges after inlining as well.

### 2.5 A clean build can fail because of dead code (A11 is false)

**Case `debug`.** `B.unused`, which nothing refers to, gets a `Debug.log`. The clean `--optimize` build fails with DEBUG REMNANTS, naming B; so does today's warm
build. The check covers every module of the project, not the live set (`../Builder/Generate.elm:964`).

The changed fact is the body of `B.unused`. It has no reader, so 5.2 reuses the bundle and reports success. The design names A11 as a risk; it
is not a risk but false. The repair is cheap: keep the "uses Debug" bit per module and check it before step 2.

## 3. READ

### 3.1 The cycle search is placed before the merge that it depends on

Step 4 searches for call cycles before step 5 runs the settles and the merge. The compiler merges specs that have become equal, rewrites the references
(`Monomorphize/Solver/Monomorphize.elm:1240`), builds the call edges from the result (`:1273`, `:5929`), and only then looks for recursion
(`MonoOpt/InlineSimplify.elm:1606`). If `f1` calls `f2`, and both are specs of `f` that merge, the merged spec calls itself, is recursive, and may
not be inlined. Before the merge there is no cycle. The search must come after the merge. I did not build an example of an edit that does this.

### 3.2 Decisions read the program directly, not only contributions

Step 3 sends changed program facts to *units*. Some decisions read them too, for globals that are only members of a lambda set:

- `settleVarSuccessors` reads the declared arity of a member's global (`Monomorphize.elm:2434`);
- the origin of a member depends on whether its global stands for a constructor, found by following up to eight definitions' **bodies**
  (`Monomorphize.elm:6068`, `:6082`);
- constructor shapes and kernel-visible types read type declarations.

This contradicts A5 as worded. Each needs an edge from the program fact to the decision.

### 3.3 The candidates of `matchSpec` are the specs alive after inlining

Point 4 of section 5.3 names this test but not its candidates. They are the registry entries left by the second prune (`AbiCloning.elm:951`,
`Prune.elm:384`). So an edit that only makes an instance die through inlining can make a call elsewhere unique. The index must follow the second mark.

### 3.4 The compiler does not record what its inliner reads

Which bodies were copied into a spec is recorded only when reporting is on (`InlineSimplify.elm:2284`, `:3170`). A body can also be read and then
declined; at least one such case is recorded in the same table (`:5693`), and all of them must be. This is work that section 5.3 should list.

## 4. The rule table, row by row

| Row | Judgement |
|---|---|
| Per-spec result | Right. The limits of the inliner (4 rounds, 1,000 copies per function) are inside one spec, so running it again is right |
| Union, support counts | Right for sets. **Wrong as a default** for tables where an entry has a value: port registrations keep the first writer's (`Monomorphize/Solver/Translate.elm:1233`), and hoists as in 2.3 |
| Election, uniqueness, consensus | Right, given the full list of keys. Two are missing from the document: forwarders and hoist ranks |
| Fixpoint, by SCC | Right for `StructReturn` (greatest) and `ParamSplit` (least). I looked for a budget or round limit that would make it wrong and found none: one is a worklist without a limit, the other crashes past a bound it cannot reach while it is monotone. "SCC" must mean cycles of the *decision's* dependencies. For `ParamSplit` these run from caller to callee and back, so they are not the call cycles of the last row |
| Path-dependent solver | Right, and needed: solving only part would be wrong |
| Live set, call cycles | Right, but there are two live sets, and the cycles come after the merge (2.4, 3.1) |
| *Missing row: counts and thresholds* | The number of buckets of a module changes at 256, 512, … specs (`GenerateMlir/Units.elm:153`). No support count goes from or to zero. Section 7 mentions a bucket split as a test, but the table has no rule, and the replay engine stops when the unit numbering differs (scale report, section 12 B), so this is untested |

**"Put the SCC back and solve it"** is therefore sound for the two fixpoints it applies to. Constant thunks are a memoised walk whose result does not
depend on the order (`GenerateMlir/ConstThunks.elm:151`), and the last part of hashed workers is a least fixpoint. The template of a hashed worker comes from the first asker in SpecId order; the
source says this should not show in the output (`GenerateMlir/HashedSpine.elm`, comment on `demand`). I did not test it.

## 5. "No stage reads a later one's result"

I tried to break this and could not. The passes from the settles to the units each read only earlier tables. Two qualifications:

- The document marks it **R**. The passes report says READ for each step and ARGUED for the whole. It should be marked A.
- It is a statement about today's order. Sections 2.4 and 3.1 show that the order in 5.2 is a different one.

## 6. Claims stronger than their evidence

| Claim | What the evidence supports |
|---|---|
| Section 1: the engine "misses nothing (M)" | True from the point where all changed program facts are given. New decision values were also taken from the clean build (question 2 in section 9 says so; the summary does not) |
| Section 1: "about 3 to 5 s for most edits" | Marked E, so not misleading by itself. But "most edits" means edits of a corpus "made to stress the compiler", and section 9 says the distribution of ordinary edits is unknown. The estimate leaves out translating new specs, solving the type decision again, merging, choosing workers and the program facts |
| 4.2: the theorem, "under assumptions A1 to A11" | Correct as a conditional. For Eco A11 is false (2.5), and A5 and A3 do not hold as worded (3.2, 2.3) |
| 4.3: 171,691 builds, all 33 faults caught | Strong evidence for the algorithm. The toy has no alias forwarding, eta expansion, forwarder election or hoist ranks, so it says nothing about them. It does have signatures as a stage 0, which the design dropped |
| 4.3: two chains "ended equal to the start (M)" | True of the ends. In 3 of the 38 steps, each at x12-e4, the store differed from a clean one in six records (merge ties, scale report section 12 B). The theorem claims equality after *every* step, so this belongs in the document |
| 5.2: "a bail-out costs little" | The number of units is known only for the facts changed so far; members, origins and types add readers later. Also, today's path needs an up-to-date state file, definitions file and fragment cache. The document does not say whether an incremental build keeps them |
| 5.2 step 2: "If no fact changed, reuse the bundle" | Safe only with the module-level checks of 2.5 and an intact old output |

## 7. SUSPECTED

- **Failures by comparison.** Several checks compare all names and crash on a clash. An incremental build must test new names against a stored
  index, or it succeeds where a clean one crashes. Such clashes are rare and cannot give wrong code silently.
- **Kernel declarations.** Units that declare one kernel function must write equal copies. If a unit from the cache and a new unit disagreed, I found no
  check in the front end for it. I did not try to produce such a pair.

## 8. What I would change in the document

1. Add stage 0 (pre-mono facts and signatures) to 4.2 and 5.2, with recorded reads per definition, and make shadow mode compute its input from the edited modules only.
2. Order step 5 as the compiler does: settles, merge, **cycles**, representation, inlining, **second mark**, and so on.
3. Add forwarders, hoist ranks and the direct program reads of 3.2 to section 5.3, and a row for thresholds to the table.
4. Run module-level checks before step 2.
5. Use the six cases that change code (`alias`, `eta`, `sig`, `forwarder`, `hoist`, `mark2`) and `debug` as the first hand-made tests. As far as I can tell, no corpus edit was aimed at them.

## 9. Limits

- I read the files named in the task in part, following the inventory of the passes report and the places where a pass looks at another spec. I did not read
  `Translate.elm`, `Expr.elm`, `EraseWrappers.elm`, `NullableMaybe.elm` or `TaggedUnions.elm` in full. There may be more channels.
- An eighth case, `ctor`, was meant to show 3.2. The unedited spec was translated again by today's compiler, through a recorded read, so it proves nothing about 3.2.
- All programs have three to four small modules. How often these channels fire in real edits I did not measure.
