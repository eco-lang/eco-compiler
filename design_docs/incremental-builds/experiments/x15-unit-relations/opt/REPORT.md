# Track `opt`: what an optimised spec depends on (MonoOpt, Steps, second prune)

Paths are under `/work/compiler/src/Compiler/` unless they start with `/`. Cases are in `/tmp/rel/opt/cases.py`; run one with
`timeout 100 python3 /tmp/rel/h.py /tmp/rel/opt/cases.py /tmp/rel/opt CASE`. In every case I ran that built (all but `rs-debug`), the warm
output equalled the clean output. All cases are small programs in optimized mode, unless "dev" is said. PROVED = a case shows it; READ = from the source; SUSPECTED = neither.
M/S/U/B as in the brief. I measured no times, and I did not look at back-end work (B) beyond "the fragment differs".

## 1. Most important findings

1. **One use of `Maybe Shape` anywhere changes `Shape` everywhere.** `Shape` stops being a tagged union, so every builder and matcher of it is generated again with other code, with no import path (OP-1).
2. **Pass-through code is regenerated too.** For tagged and nullable types its text is identical, so that work is wasted. For an erased wrapper the text does change, at least in an attribute (OP-2).
3. **A new caller of a higher-order function regenerates the unit of the only other caller, with identical bytes** (OP-10). The slice hashes a closure stamp that code generation does not read on a direct call. This looks cheap to fix.
4. **A new caller can take a direct call away from a third function.** `Mid.run` lost its fast call because an unrelated module used `Lib.step` with another function (OP-12).
5. **The first erased wrapper of a program regenerates every unit that mentions any custom type** (OP-5). Wasted; cheap to fix.
6. `type T = T (Box T)` anywhere un-erases `Box` at all types (OP-3). A `Maybe X` port un-nullables `Maybe X` everywhere (OP-6).
7. Three elections depend on who else exists: representative closure, kernel forwarder, dropped member of a nullable cycle (OP-11, 13, 8). Hoist ranks are a fourth (OP-16), and there the two bodies were byte-identical, so they could simply be shared.
8. Inlining has no depth limit of 4: an edit eight modules down reached the caller (OP-20). It only flows from callee to caller.

## 2. Table

"X <= Y": X depends on Y. "Remote" = no import path needed between the edited module and the one redone.

| id | relation | path | trigger edit -> redone | kind | stabiliser and its cost | mark, file:line | old id |
|---|---|---|---|---|---|---|---|
| OP-1 | form of a tagged union <= any nullable type that has it as its field | same type, remote | first `Maybe Shape` in the program -> U of all that build or match `Shape` | REPRESENTATION | Let tagging win from the declaration of `Shape`; `Maybe Shape` is then boxed. Cost: §3.1 | PROVED `maybe-untags`; `MonoOpt/TaggedUnions.elm:164` | new (G-47) |
| OP-2 | slice of pass-through code <= layout of each type it mentions directly | same type | any flip of OP-1, 3, 6, 7, 8 -> U of the holder | ARTIFICIAL for tagged/nullable; REPRESENTATION for erasure | Hash only what code generation reads from the layout at a pass-through position; needs an audit of the readers | PROVED `maybe-untags`, `null-word2`; `GenerateMlir/Slices.elm:842`, `:987` | new |
| OP-3 | erasure of a wrapper, all instances <= every instance of the same type constructor | same type constructor, remote | `type T = T (Box T)` anywhere -> U of all users of `Box` at any type | REPRESENTATION, the per-constructor part ARTIFICIAL | Exclude only the instances on the cycle. Soundness not checked | PROVED `rec-unerases-int/-str`, `unerase-ctl`; `MonoOpt/EraseWrappers.elm:808` | new, N7 |
| OP-4 | the same <= one instance that a kernel sees, or that meets a type variable | same type constructor, remote | an unlisted kernel use; a value seen at an open type | REPRESENTATION | As OP-3; or decide from the declaration plus a deny list | READ; `EraseWrappers.elm:808`, `MonoOpt/KernelVisible.elm:471`, `:548` | N7 |
| OP-5 | slice of every spec that mentions a custom type <= "was any wrapper erased in this program" | nothing but the same program | first (or last) erasable wrapper -> U of all of them, bytes identical | ARTIFICIAL | Hash `printShapes` only where it differs from `ctorShapes`. Free, output unchanged | PROVED `first-erased`, control `unerase-ctl`; `Slices.elm:1010`, `EraseWrappers.elm:1273` | new |
| OP-6 | nullable form of one instance <= ports, flags and kernels that see that instance | same type instance, remote | `port save : Maybe String -> ..` -> U of all users of `Maybe String` | REPRESENTATION | Convert at the boundary, so ports do not decide. Cost: a converter per port; not measured | PROVED `port-unnulls`; `MonoOpt/NullableMaybe.elm:464` | new |
| OP-7 | null word of the outer type <= words the payload type can be | nested field type | payload type becomes nullable, or gets a constructor without fields -> U of builders and matchers of `Maybe Inner` | REPRESENTATION | One fixed null word per nesting level of the *declaration*; a conflict makes the outer type boxed | PROVED `null-word2`; `null-word` changed slices only; `NullableMaybe.elm:176` | new |
| OP-8 | which member of a nullable cycle is dropped <= least layout key among all candidates | shared field type, remote | a new type that holds a member and sorts first -> U of the cycle's users | ARTIFICIAL | Drop the least member *of each cycle*, not where the walk enters. Free; output differs from today's once | PROVED `cycle-elect`, control `cycle-ctl`; `NullableMaybe.elm:176` | new |
| OP-9 | erased wrapper of a function type: `_caf` spec exists <= the erasure | as OP-3 | the same edit -> spec `inc_caf` appears or goes, U of its owner and users | REPRESENTATION | Follows OP-3 | PROVED `fn-wrapper2`; `MonoOpt/GlobalOptimize.elm:450` | G-12 |
| OP-10 | slice of a direct call of global g <= the other specs of g with the same layout | same callee, remote | `Hof.app` gets a second caller with its own function -> U of the first caller, bytes identical | ARTIFICIAL | Leave the stamp out of `callInfoE` for direct calls, or do not stamp them. Free, output unchanged | PROVED `hof2`, `hof2a`; READ that it is unread: `GenerateMlir/Expr.elm:1806`; `Slices.elm:1435`, `MonoOpt/AbiCloning.elm:2242` | G-17, G-18 |
| OP-11 | target of a fast closure call <= least symbol among all copies of that closure | shared lambda, remote | a caller that sorts first copies the same function -> U of the function that makes the call | ARTIFICIAL (choice), OPTIMISATION (fast call) | Emit the evaluator under a name made from the source lambda and its layout. Cost: an emitted copy per lambda and layout | PROVED `rep6i`, control `rep6-ctli`, with the inline threshold raised to 25; `AbiCloning.elm:732`, `:3058` | G-19, N8 |
| OP-12 | fast call through a value <= "exactly one spec of g fits" | lambda-set member, remote | second spec of `Lib.step` at the same layout -> U of `Mid.run`, call becomes generic | OPTIMISATION | Put the spec, not only the global, in the lambda-set member | PROVED `papres`; `AbiCloning.elm:3526`; READ for `matchSpec` `:3676` | G-21, G-22, N3 |
| OP-13 | callback that is a kernel function <= least symbol among specs that only call that kernel | nothing but the same program | `AaUp.up` becomes a bare `Char.toUpper` -> U of `Mid.conv` | ARTIFICIAL | Synthesise one forwarder per kernel and layout, named from both. Cost: a few small functions | PROVED `rs-forwarder`; `AbiCloning.elm:1161`, `:1996` | N8 |
| OP-14 | fast call <= all copies of the closure have equal fingerprints and capture layouts, and none is blocked | shared lambda, remote | one differing copy -> no fast call | OPTIMISATION | As OP-11 | READ; in `rep7` a copy with another capture type only made a second spec; `AbiCloning.elm:732`, `:3880` | G-16, G-18 |
| OP-15 | arity hint of an unknown call <= all closures and all specs of the members in its set | lambda-set member, remote | one member with another number of parameters -> hint goes | OPTIMISATION | Take the arity from the member's own definition | READ; my case `arity-set` did not show it; `MonoOpt/MemberArity.elm:192`, `:395` | new (G-23) |
| OP-16 | name of a hoisted constant <= other hoists with the same content but unequal bodies | equal content, remote | `Aaa` gets the same list at an open type -> U of `Zed`, name gets `_1` | ARTIFICIAL | Share hoists by content key, §3.6. Free in size | PROVED `rs-hoist`; `MonoOpt/CafHoist.elm:421`, `:621` | G-28, N9 |
| OP-17 | build succeeds <= number of hoists <= 8,192 | nothing but the same program | one constant too many -> crash | ARTIFICIAL | A limit per module or none | READ; `Pipeline/Steps.elm:1086` | N9 |
| OP-18 | a spec exists <= it is still referred to after inlining | caller to callee | last use as a value becomes a call -> spec gone, U of its module | ESSENTIAL (liveness), OPTIMISATION (this precision) | Prune only before inlining. Cost: §4 | PROVED `rs-mark2`, `last-use`; `Monomorphize/Prune.elm:148` | G-11 |
| OP-19 | candidates of OP-12, 13, 15 <= liveness after inlining | through n others | an instance dies by inlining -> a call elsewhere becomes unique | OPTIMISATION | Goes with OP-12 and OP-13 | READ; `Prune.elm:384`, `AbiCloning.elm:951` | G-11 |
| OP-20 | body of X <= bodies copied into it, at any depth | along imports, through n | edit of `C8.f` -> U of `U`, eight modules up | OPTIMISATION | Inline only within the package or module: +4.9 % (X3 R1, package only) | PROVED `chain`; `MonoOpt/InlineSimplify.elm:970` | G-1, G-4 |
| OP-21 | whether Y is copied <= size of Y, whether it calls a parameter, name lists | along imports | `C8.f` grows past 10 -> U of `U`, and a new unit for `C8` | OPTIMISATION | Decide from the source definition and put the bit in the interface; loss not measured | PROVED `chain-thresh`; `InlineSimplify.elm:3101` | G-2, G-5, G-6 |
| OP-22 | whether Y is copied <= Y lies on a call cycle | inside one source recursion group | an edit that closes the cycle, in the same module | ESSENTIAL (termination) | The source recursion group decides the same or more; may block a few copies | READ; `InlineSimplify.elm:1606`, `:3136` | G-3 |
| OP-23 | a call's form <= callee is a constructor, its arity and stages | along imports, or lambda-set member | `B.mk = C.Box` becomes a function -> U of `Mid.total`, no import path | ESSENTIAL for direct calls | None needed for direct calls; for members as OP-12 | PROVED `rs-ctor`; `GlobalOptimize.elm:1266` | G-23 |
| OP-24 | list loops <= up to two hops of `Into` functions; callback stamps of `List` functions | along imports, or lambda-set member | the forwarded function changes form | OPTIMISATION | Decide from the callee's definition | READ; `MonoOpt/ListTemplate.elm`, `AbiCloning.elm:1031` | G-29 |

## 3. The surprising ones

### 3.1 `Maybe Shape` untags `Shape` (OP-1)

    type Shape = Circle String | Square String      -- module T
    find : Int -> Maybe T.Shape                     -- new in module Far

`Make` built `Circle s` as the word of `s` with a tag in it; after the edit it allocates an object. `Take` changes from `eco.untag` to `eco.project.custom`.
Neither was edited, and neither imports `Far`.

- **One-sided rule.** Decide `Shape` first, from its own declaration. Then `Maybe Shape` is boxed when `Shape` can be tagged. `Maybe Shape` then depends on `Shape`, never the other way.
- **What is lost.** `Just` around such types allocates again. The repository measured that `nullable-payload` blocks 18.5 % of the custom allocations in the self-compile
  (`/work/plans/constructor-representation-followups.md:1011`). That is the size of the group the two rules compete for, not the loss of swapping them, which nobody measured.
- **Context.** All constructor levels together cut custom allocations by 22.5 %, with wall time flat (`/work/plans/constructor-representation-levels.md:1373`). Tagging itself: −2.6 % allocations, −0.6 % time, within noise
  (`-followups.md:1140`, `:1147`). So a small loss of precision here is unlikely to show in run time on that program. I infer this; it was not measured.

### 3.2 Code that only passes the value (OP-2)

| Flip | Code that passes one value | Unit redone |
|---|---|---|
| tagged <-> boxed | identical (`Pass.pick`) | yes |
| null word changed | identical (`Hold.pick`) | yes |
| wrapper erased, payload a String | one attribute differs: `eco.logical_param_types` `"value"` / `"custom:0:1:v"` | yes |
| wrapper erased, payload an Int | really differs: `i64` / `!eco.value` parameters and results | yes |

`Pass.drop`, which handles only `List Shape`, kept its slice: a type *inside* another type is hashed without its layout (`Slices.elm:842`).
So the wasted work is limited to code with a value, parameter or result of the type itself.

### 3.3 A second caller of a higher-order function (OP-10)

    Mmm.go n = .. Hof.app (\x -> x * 3) n        -- not edited
    Zzz.go n = .. Hof.app (\x -> x - 8) n        -- new

Each function argument gives its own spec of `Hof.app`. With one spec, AbiCloning stamps the direct call in `Mmm` with a fast evaluator. With two that differ, it does not.
`callInfoE` hashes the stamp, but `generateCallByKind` reads it only for the generic and unknown call kinds. The fragment of `Mmm` was byte-identical.
A third caller changed nothing (`hof3`), because the stamp was already gone. So the cost falls on edits that take a spec count from 1 to 2 or back.

### 3.4 An unrelated caller makes a call slower (OP-12)

`Bas` passes `Lib.step f n`, partially applied, to `Mid.run`. While `Lib.step` has one spec, `Mid.run` calls it directly (`singleton_fast`).
`Oth` then uses `Lib.step` with another function, and the call in `Mid.run` becomes `segmentation_unknown`. The lambda-set member names the global, not the spec.
Stamps of this kind were measured as flat in wall time (`/work/plans/lss-post-settle-fn-global-devirt.md:410`, `lss-pap-fast-stamp.md:846`), so dropping them would be cheap by that evidence.
Restricting all of AbiCloning to the own module cost +2.9 % (X3 R3), with the home module allowed +3.3 %.

### 3.5 Elections (OP-8, OP-11, OP-13)

All three have the same shape: the least name among all present wins, so a newcomer with a smaller name takes over. The controls with a name that sorts last changed nothing.
The remedy is also the same: name the thing from its content (source lambda and layout; kernel and layout; the cycle itself), so that nobody needs to be elected.
This keeps warm output equal to clean output, because the name is a function of the program and not of history.

### 3.6 Hoist ranks (OP-16)

`[ ( 1, [] ), ( 2, [] ), ( 3, [] ) ]` in two modules has one content key. The bodies are not `==`, because each has its own type variable number, so there are two hoists, `_0` and `_1`, ranked by owner.

- **Best fix:** share by the key of `dataContentKey` (type layout, literals, constructor symbols) instead of by `==`. In the case above the two functions were byte-identical apart from their names. I believe equal keys always give equal code, since the key fixes everything that constant data is built from, but I checked one case only.
- **Second best:** name each from its owner (`<owner>_hoist_k`). This is also independent of history, but loses sharing across modules, and `k` shifts when the owner gains a constant.

Constants at closed types are already shared without a rename (`hoist-share`).

## 4. Cheapest local version of each decision, and its loss

| Decision | Local or one-sided version | Loss | Measured? |
|---|---|---|---|
| Erasure | per instance; or from the declaration plus a deny list | wrappers on a cycle or seen by a kernel must be known from the declaration | Level 1 allocations −76 % with erasure (`-levels.md:1369`); not for a local rule |
| Nullable | from the declaration; ports convert | boxed `Just` where the payload can use the null word | `Just` that qualify were 17 % of custom allocations (`-levels.md:1384`); not for a local rule |
| Tagged | from the declaration (§3.1) | see §3.1 | no |
| Inlining | within package | −23 % inlined calls | **+4.9 %** (X3 R1) |
| Inline candidacy | from the source definition, before specialisation | some type-dependent sizes | no |
| Prune after inlining | not at all, or per module | dead specs stay | output −13.94 %, specs −22.6 % with it (`post-inline-dead-spec-prune.md:344`); the figure dates from a compiler with 43,827 specs |
| Closure stamps | only when the closure is in the own module | −16 % stamps | **+2.9 %** (X3 R3) |
| "Exactly one spec" stamps | none | generic calls | flat wall when added |
| Kernel forwarders | synthesised | a few functions | no |
| Constant hoisting | by content key | none expected | no |

X3 is one program (the compiler), three runs per arm, dated 2026-10-06, from before the present pipeline. The arms compound: all restrictions together cost +11.9 %.

## 5. Looked for and not found, or off by default

- **Staging classes** (G-13, G-14, G-15): the solver is gone. Regrouping reads one spec (`MonoOpt/Staging.elm`).
- **Recursion through a cycle closed in another module:** cannot arise from source calls, since modules do not import each other in a circle (READ). Specs that merge might add a cycle; see §8.
- **A single-use rule in the inliner:** there is none, so the number of callers does not decide copying.
- **Order-dependent names** (G-8, G-10, G-20, G-26): local names count per node, closures are named from their owner, kind numbers come from hashes.
- **Off by default:** arity raise (G-7), partial copies of higher-order functions, borrow inference (G-24), general CSE, constant dedupe (G-27), full hoisting. The hash-only CSE that is on reads one body.
- **Purity** (G-25): it is computed on every build for hoisting, but in data-only mode a constant can mention only constructors, so it decides nothing (READ).
- **`FloatMinMax`, `KnownCtorCase`, `LetGroup`, `ReturnArity`:** they read one spec, plus the callee's constructor name and arity for `KnownCtorCase` (READ; I read `KnownCtorCase` and `LetGroup` only in part).
- **A `Dict k Shape` compared with `==`:** does not make `Shape` visible to kernels, because fields that are bare type variables are not followed (READ, `KernelVisible.elm:548`).
- **Development mode:** lambda sets are off, and the cases for OP-10, 12, 13 showed no remote effect; nor did OP-16, as constants are not hoisted. OP-1, 5, 6 and 20 remain (PROVED, `dev-*` cases).

## 6. Account of the old catalogue

| Old row | Now |
|---|---|
| G-1, G-4 | OP-20. "To depth 4" is no longer right |
| G-2, G-5, G-6 | OP-21 |
| G-3 | OP-22 |
| G-7 | off |
| G-8, G-10, G-20, G-26 | gone (stable names) |
| G-9 | an inlined closure is now named from the spec that holds it; no dependence left beyond OP-20 |
| G-11 | OP-18, OP-19 |
| G-12 | OP-9 for the `_caf` spec, OP-14 for the blocked member |
| G-13, G-14, G-15 | gone |
| G-16, G-17, G-18 | OP-14, OP-10 |
| G-19 | OP-11; the order is now by symbol, not by SpecId |
| G-21, G-22 | OP-12 |
| G-23 | OP-23 |
| G-24, G-25, G-27 | off, or without effect |
| G-28 | on for constant data: OP-16, OP-17 |
| G-29 | replaced by `ListTemplate`: OP-24 |
| G-41 | copyable bodies for `Bytes.encode` are chosen here (`InlineSimplify.elm:200`); the reader is in code generation |
| G-47 | OP-1 to OP-8 decide the layouts; the readers are in code generation |
| G-30 to G-40, G-42 to G-46, G-48 | not in my segment |
| F-41 | the first prune, before my segment; the second is OP-18 |

| Channel in `passes.md` | Now |
|---|---|
| N3 | OP-12 |
| N7 | OP-3, OP-4 |
| N8 | OP-11, OP-13; `HashedSpine` is not mine |
| N9 | OP-16, OP-17 |
| N1 | its reader is OP-14; the writer is in monomorphization |
| N11 | the `_caf` spec comes from OP-9; its placement is in `Units` |
| N12 | in my segment only the closure kinds: two members with one hash crash the build (`AbiCloning.elm:3316`), READ. A hash clash is the only trigger |
| N13 | in my segment raw type variable numbers and SpecIds are compared with `==` in OP-12 and OP-16 and, as I read it, in the fingerprints of OP-14 |
| N2, N4, N5, N6, N10 | not in my segment; not checked here |

## 7. Coverage

- **Read in full:** `RepresentationChoice`, `Representation`, `KernelVisible`, `EraseWrappers`, `TaggedUnions`, `FloatMinMax`, `ListCombinators`, `ListTemplate`, `ReturnArity`, `MemberArity` (from line 45), `Prune`.
- **Read in part:** `CafHoist` (most), `AbiCloning` (about two thirds), `InlineSimplify` (about half), `NullableMaybe`, `KnownCtorCase`, `Staging`, `LetGroup`, `GlobalOptimize`, `Steps`, the driver in `Generate.elm`, `Config`, `Slices`, `Cse` and `CsePurity` (first third), `RepresentationMeets`, `Visibility`.
- **Module comment only:** `CafDedupe`, `Borrow`. **Not read:** `Borrow/`, `CafCensus`, `CseCensus`, `GenCallCensus`, most of `StableNames`.
- **Documents:** X3 in full; of `/work/plans` and `exp-x7*` only lines found by search. The `exp-x7*` hits gave no cost for a decision in this segment.

## 8. What I am unsure of

- **OP-10:** I read the two call kinds that use the stamp and saw identical bytes in the cases. I did not check every other reader of `fastEvaluator` for direct calls with too few or too many arguments.
- **OP-3:** I do not know why the rule is per constructor. The reason may be soundness (member origins are rewritten by constructor name), so the per-instance idea needs a check first.
- **OP-8 and the declaration rules** change today's output once. They keep warm equal to clean, but I built none of the stabilisers in this report.
- **OP-11** needed a higher inline threshold than the default in my case. A function of cost 10 or less that makes a closure should show it by default, but none of my attempts at the default threshold did.
- **OP-14, OP-15** are from reading alone, and one attempt at each did not show the effect.
- **Merged specs and recursion:** two specs of one global that call each other and then merge would become recursive and stop being copied. SUSPECTED, as in `review-sound.md` 3.1.
- **How often** OP-2, OP-5 and OP-10 waste work in a large program is not measured. OP-5 should be rare, since large programs nearly always have an erased wrapper.
