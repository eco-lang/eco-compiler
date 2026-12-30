---
status: not-started
updated: 2026-12-28
---

# An order of specs by key, checked, with direct lambda calls as a layer of their own

**Goal:** make "a spec only mentions what its key lets it see" a checked property of the monomorphized program. Then cycles of specs stay inside one place in that order, as cycles of definitions stay inside one module in Elm source. No unit is regrouped and no direct call is given up.
**Status of this plan:** an outline. It records a suggestion made on 2026-12-28 from an analysis of dumps. No compiler was built with any of it.
**Follows:** `design_docs/incremental-builds/02-ownership-and-dependency-direction.md` (requester ownership), `08-dependency-relation.md` section 3, experiments X2 and X7b. A follow-up of `per-module-work-skipping.md`, which does not need it.

M = measured on dumps of the base build of the compiler's own source (optimized mode, container on a Xeon 6521P, 24 CPUs, 15 GB; do not compare with other machines), R = read in the code, E = estimated or argued. A *spec* is one function at one set of types.

## Why
In Elm source every cycle of definitions lies in one module, since modules cannot import each other in a circle. So a module can be compiled after its imports, and facts flow upward only. After monomorphization this is lost, if a spec is counted to the module that *defines* its function:
- 335 cycles of specs (1,834 specs) span more than one unit at the end of the late passes, and 500 of 550 units form one cycle (M).
- The usual case: own code calls `List.map` with a lambda, and that instance of `List.map` calls the lambda back. 79 of the 96 cycles that span modules are of this kind (M).

The earlier study restored the property with a *copy* of each instance per requesting module: 2 cycles across owners were left of 1,232. Copies cost 19.5 % more code and change the output. This plan gets nearly the same with no copy.

## The rule
- **seen(s):** every module named in the key of s, and all that those import. The key names the function's own module, the modules of the types in its type arguments, and the modules of the functions and lambdas in its lambda sets, with what *their* keys name.
- **The property:** if s mentions t, then seen(t) lies within seen(s).
- **Why it should hold (E):** what s refers to is built from its own source, so from its module's imports, and from its type arguments and lambda sets, so from its key. Inlining copies only such references. Round a cycle all the seen sets are then equal.
- **A home for scheduling:** the lowest module that sees all of seen(s). Where no single module does, the first in a fixed order (number of modules it imports, then name). It is a function of the key and the import graph only, never of who calls s or of the order of work.
- "Pull it up to the caller", the rule as first put, does less well: with several callers it leaves cycles of 23 to 317 units, and it moves specs when a caller comes or goes (M).

## What was measured (M)
- **Mentions never break it:** 0 breaches among 115,497 mentions after monomorphization, 112,008 after representation, 102,353 after inlining, 97,547 at the end. The same for entry nodes, facts read in code generation and copied bodies.
- **So with homes by key:** no cycle of specs spans two homes and the graph of homes has no cycle, for all of these edges.
- **One kind of edge breaks it: a direct call to a lambda that lives in another spec.** 191 of 8,806 such calls go outside what the caller sees, from 191 callers to 158 specs. They alone tie 157 to 256 homes into one cycle.
- **Why (R from the breaching edges, not traced in the code):** a lambda set names a lambda by its function and its captures, not by the *instance* of the function that holds the closure. `Dict.foldr` for a lambda of `Data.Map.foldr` sees `Data.Map`; the closure is in an instance of `Data.Map.foldr` made for a type of a higher module. A mention never needs that instance. A direct call does.
- For 181 of the 191 no closure of that lambda lies within sight, so choosing another closure does not help. Letting a member bring the modules of the specs that hold its closure made it worse: 1,896 mentions then broke the rule.
- **Not shown by small programs:** the 31 programs of `test/relations` and three written to be hard give 0 breaches, also for lambda calls.
- **Keys must be the compiler's own.** Taken from the state file's filing keys, 851 mentions break the rule, all into kernel functions whose filing key names one of many types. Hoisted constants have no key: place them by what they refer to.

## The suggestion: put the passes in an order, drop nothing
Leaving the 191 calls indirect would give a graph with no cycle. **Decided (user, 2026-12-28): not that way.** Direct calls are faster and are kept.

The direct calls are made late already (R). The order is representation, inlining, prune, then global optimization, and inside it `AbiCloning.abiCloningPass` stamps the calls (`MonoOpt/GlobalOptimize.elm`, `globalOptimizeWithStats`). The inliner never sees a stamp. So:

| Layer | Passes | Reads across specs | Order by key |
|---|---|---|---|
| A | representation, inlining, prune | mentions only | holds, 0 breaches (M) |
| B | the table of lambda-set members | all closures of a member, from the whole program | not needed: a whole-program decision, as the work-skipping plan already has it |
| C | stamping, staging annotation, CSE and hoisting, code generation | the table of B; the target's symbol and signature | not needed, **if** nothing here waits for another spec's result of the same layer |

The 191 upward reads are in layer C. They are reads of facts, not of work in progress, so they need no order (E). A drop of the direct calls, to be found again by LLVM, would be worse: LLVM sees a direct call only where the closure is built in the same function.

## Stages
**Stage 0: check the claim about layer C.** For each pass after stamping (`annotateCallStaging`, borrow inference when on, CSE, hoisting, the tables of code generation, slices): does it follow a stamped call to read what the *same pass* made of the target?
- `$sret` and `$psplit` do follow calls, and are solved over the whole program from the start in any case (16 ms, M in the work-skipping investigation).
- If a pass does: it gets a layer of its own, or its read becomes a stored fact.
- **Stop here** if a pass cannot be put in a layer without losing a direct call or an optimization. Then the property holds for layer A only; say so in this plan and keep stage 1 for layer A.

**Stage 1: the check.** A test build computes seen(s) for every spec and counts the mentions that leave it, after monomorphization, after representation, after inlining and at the end.
- **Limit:** 0 breaches on the compiler's own source, the E2E programs and `test/relations`.
- Direct calls to a lambda are counted apart. Each breach among them must be of the one known kind (a member's closure in an instance out of sight). Any other kind fails.
- Write a small program that shows such a call; none exists yet.
- A new invariant row beside MONO_047 and MONO_048: what a spec may mention, by its key.
- **What it is for without any other stage:** a new pass that reads against the order is found on the day it lands. Today such a relation is found only when an incremental build goes wrong.
- The data is there before code generation: `MemberNames` names every member of a key (R). Cost of the check: not measured.

**Stage 2, only when something needs it: schedule layer A by home.** Units and fragments stay as they are (module, split into buckets). Only the order in which specs go through layer A changes.
- **Who would need it:** wide edits (`x12-e4` would work on about 36 homes, not 148 units; E, homes of new specs partly guessed), and running layer A for several homes at once. The graph of homes is 35 levels deep and its longest chain holds about 12,000 of 54,252 specs, so at best about 4.5 times faster (E).
- **Who does not:** `per-module-work-skipping.md` with keys per spec and per pass. It redoes a median of 4 specs after an edit, in simulation, without any order.
- Output must stay byte for byte what it is today. An order of work may not reach the output; the shuffle gates (`test.shuffle`, `test.shuffleSolver`) must stay green.

**Not planned: regrouping the units by home.** Recorded so that it is not tried again without new facts:
- the largest unit grows from 397 to 3,606 specs, and 38 homes hold over half of all specs (M);
- every cached fragment is lost once (E);
- a new import between two modules moved specs in 24 of 40 random tries, at worst about 700 (M);
- small edits gain nothing: one changed spec in `Compiler.IR.Mono` would run 4,192 specs, against 151 today (M, simulated).

## What the order does not give
- **Facts that flow from callers or the whole program** stay as they are: which specs are live, `$hashed` (callers decide, CGEN_098), the types that kernels see, the arity of a member. With the order it is one pass up, one pass down and the whole-program decisions, not "import order and nothing else".
- **A spec that loses its last use** in a unit where nothing else changed (rule 5 of the work-skipping plan) stays possible: such units fall from 12 to 3 over the 27 edits, not to 0 (M, simulated).

## Not verified
- Stage 0 itself: the table above is from reading the order of the passes, not from an audit of each.
- That nothing in layer A reads a stamp. The stamps do not exist yet when layer A runs (R), but a later change could move a pass.
- The check on any program other than the compiler, at size. The small programs have at most 110 specs.
- The 27 edits with real keys: the homes of new specs were guessed from their references. The keys of the edited builds were not dumped.
- That a build after an edit gives the same homes as a clean one. Argued from "a function of the key and the import graph", not tested.
- The import graph in the analysis came from a script that reads source text, not from the compiler.

## Open questions
1. Is the check worth a gate of its own, or a bit of the `relations` gate?
2. Should the lambda set name the instance that holds a closure? Then the 191 calls would lie within sight, at the price of more instances. Not measured. It changes keys, so every symbol.
