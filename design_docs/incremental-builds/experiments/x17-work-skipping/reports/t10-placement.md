# t10-placement: can "cycles never span units" be restored by grouping alone?

P machine, optimized mode, the compiler's own source, base build of 2026-12-26's workload and its 27 edits, one build each.
**M** = measured on dumps or simulated from them (scripts named), **R** = read in the code, **E** = estimated or argued.
"Spec" = one definition at one type. "Unit" = the group a spec is compiled in. No partial build was made: this is about graphs, not seconds.

## Answer

1. **Nearly, but not by grouping alone.** Place each spec by its *key*: collect every module named in it (its own, those of its types, those of
   the functions and lambdas in its lambda sets, and those in *their* keys), and keep the ones that no other of them imports. Then **no spec
   mentions a spec outside what it sees**: 0 breaches at every stage, no cycle across units, no cycle of units, no copied code (M).
2. **One kind of edge still breaks it: direct calls to a lambda that lives in another spec.** 191 of 8,806 go the wrong way (M).
   They alone tie 157 units (G4) or 256 (G5) into one cycle. For 181 of the 191 no closure of that lambda lies within sight, so no better choice of closure helps,
   and pulling the readers up further made it worse (G7). The compiler would have to leave these 191 calls indirect. Then the graph has no cycle (M, on the graph; not built, cost in speed not measured).
3. **The rule as first put, "pull it up to the caller", does less well.** With several callers it leaves unit cycles even without those calls.
4. **It buys the plan little.** Small edits touch about as many specs as today; the gain is in wide edits. And rounds can be avoided without regrouping:
   `t6-organize` found that per-spec, per-pass keys need none and work on a median of 4 specs, against 100 to 200 here.
5. **Recommendation: do not regroup for this plan.**

## 1. The rules on the base build (M: `run1.py`, `run2.py`, `sizes.py`)

54,252 specs and 115,497 mentions after monomorphization; 44,646 specs and 97,547 mentions at the end. Two numbers in a cell: after monomorphization / at the end.
"Largest unit cycle" is in units. The last column adds the direct calls to other specs' lambdas (M: `lamedges.py`, on my own base dump; the same 44,646 final specs).

| Rule | Units | Largest unit, specs | its share of code | Spec cycles across units (specs in them), mentions | Largest unit cycle, mentions | the same at the end, with lambda calls |
|---|---|---|---|---|---|---|
| G0 today | 558 | 597 | 1.7 % | 270 (1,463) / 335 (1,834) | 509 / 500 | 507 |
| G1 module, no buckets | 411 | 12,792 `List` | 19.8 % | 96 (429) / 160 (797) | 363 / 354 | 361 |
| G3 one requester: there; several: pool per set | 1,736 | 2,093 | 3.4 % | 16 (115) / 16 (118) | 5 / 23 | 145 |
| G3, pool per package | 384 | 3,907 | 4.9 % | 16 (115) / 16 (118) | 320 / 317 | 320 |
| G3, lowest requester in import order | 370 | 2,098 | 3.4 % | 0 / 0 | 5 / 220 | 223 |
| G4 shallow: modules of the key's functions, not of *their* keys | 640 | 5,192 | 8.7 % | 0 / 0 | none / 22 | not computed |
| **G4 by key, all the way down** | 625 | 4,192 `Compiler.IR.Mono` | 6.2 % | **0 / 0** | **none / none** | **157** |
| **G5 by key, lowest module that sees them all** | 400 | 4,192 | 6.2 % | **0 / 0** | **none / none** | **256** |
| G6 by what the body refers to | 456 | 12,255 `List` | 19.0 % | 0 / 68 (423) | none / 391 | not computed |

- G2 (a copy per requesting module): 1.21 times the code by node size, 1.40 times the specs. Its unit graph was not computed.
- There are 446 / 471 cycles of specs with 2,419 / 2,601 specs, the largest 67.
- **G5 is the better rule I found.** Under G4 a key can name two modules of which neither imports the other: 3,553 specs in 227 made-up units.
  G5 puts these into the lowest real module that imports both, by the fixed order (number of modules it imports in all, name).

### Why it must hold (E, an argument; the measurements agree)
Let *seen(s)* be the modules in s's key and all they import. What s refers to is built from its own source (its module's imports) and from
its type arguments and lambda sets (its key). So *seen* of the reference lies within *seen(s)*. Round a cycle all are equal, hence one unit.
Inlining copies only such references.

**Where the argument stops:** a lambda set names a lambda by its function and what it captures, not by the *instance* of that function that holds the closure.
`Dict.foldr` for a `Data.Map.foldr` lambda sees `Data.Map`, but the closure is in a `Data.Map.foldr` made for a type of `Canonicalize.Error`. A mention never needs that instance; a direct call does. (Read from the breaching edges; not traced in the code.)

### Edges checked (M: `viol.py`)
References outside *seen(s)*: **0** after monomorphization, representation, inlining and at the end, and for entry nodes, facts read in code
generation, ABI references and copied bodies. After monomorphization 59,959 stay in the unit and 55,538 go strictly down.
Today 2,342 of the mentions go against import order or outside it, by defining module.

- The same from my own dump with the compiler's own keys: 0 breaches in 115,497 / 112,008 / 102,353 / 97,547 mentions at the four stages, among the call heads, and with settled types in place of the first ones (`light-base2.txt`).
- **A trap:** I first took the keys from a state file. There, 851 mentions broke the rule, into 9 targets that are only kernel functions (`Basics.append`, `Task.onError`). The filing key of such a spec names one of many types it serves.
  The tables of sections 1 and 2 use those keys with "a kernel function goes to its defining module". The compiler's own keys need no exception.
- Hoisted constants have no such key. They are placed by the modules of what they refer to.
- **Small programs** (`toys.txt`): the 31 programs of `test/relations`, two earlier counterexamples (`x7`, `x7b`) and one written to be hard
  (functions in records, lists, dictionaries, constructors) give 0 breaches and no unit cycle, also for lambda calls. **They were too small to show the 191.**

### Direct calls to another spec's lambda (M: `lamedges.txt`, `g7.txt`)
8,806 such edges at the end, 8,803 of them not also a mention. Under the key rule 191 go outside what the caller sees, from 191 callers to 158 specs.

- Callers: `Result` 83, `List` 29, `Task` 24, `IR.Mono.Traverse` 21. Targets: `Json.Decode` 83, `IR.Mono.Traverse` 30, `Utils.Main` 14.
- For 181 there is no closure of the member in sight. For 9 another live one is; for 1 the source closure is in sight but gone at the end.
- **G7, tried as a repair:** a member also brings the modules of the specs that hold its closure. One lambda breach is left, but 1,896 mentions now break the rule, since the callers of the pulled-up specs do not move with them. 352 units in one cycle. Worse.
- With these 191 edges left out: no cycle of units under G4 or G5.

### What breaks the requester rules
G3-lowest is broken at the end by 22 edges: 14 from a non-generic function whose key holds a caller's lambda (`Traverse.anyNodeType`), 8 from hoisted constants.

## 2. The 27 edits

The keys of the edited builds were not dumped. A spec in both builds has the same key by definition (its symbol is the key's hash). For new specs the home was taken from
a vanished spec of the same function with the same references, or bounded from below by what it refers to and from above by its callers; where the two differ, the upper one was taken.
That is a guess for at most 8 specs per edit, and for 654 of the 1,611 new ones in `x12-e4`. **So the G4 and G5 figures for `x12-e4` are approximate.**

| Rule | Specs that moved | Units dirty, sum (max) | Specs in them, median / max | Units dirty only because a spec vanished (edits) |
|---|---|---|---|---|
| G0 | 0 | 225 (141) | 71 / 23,242 | 12 (4) |
| G1 | 0 | 105 (33) | 71 / 24,175 | 2 (2) |
| G3 set | 19, in 3 edits | 117 (34) | 125 / 3,905 | 2 (2) |
| G3 package | 0 | 96 (26) | 124 / 7,376 | 2 (2) |
| G3 lowest | 0 | 93 (25) | 134 / 4,220 | 2 (2) |
| **G4** | 0 | 104 (34) | 92 / 9,481 | 4 (3) |
| **G5** | 0 | 101 (34) | 95 / 9,487 | 3 (3) |

- **"0 moved" is partly by construction.** A key rule can move an old spec only if imports change. The one edit that adds an import (`x12-e3`, `Dict`) adds nothing its module did not already see: 0 moved.
- **Imports changed at random** (M, 40 tries each, `impsens.txt`): a new dependency between two program modules moves nothing in 34 of 40 tries under G4 and in 16 of 40 under G5; at worst about 700 specs.
  A removed import: nothing in 38 and 37 of 40. A new module that nobody imports: nothing under either.
- **Rule 5 (an instance loses its last use) does not become local.** Such units fall from 12 to 4 (G4) or 3 (G5), but 3 edits still have one:
  `x13-e5` (the pretty printer's module) and `x13-e6` (`Name`, `String`) among them. A plain function lives in its own module though its last user was elsewhere. So rule 5 stays.

### One pass over the units with early cutoff (M: `wave.py`, a simulation)
A unit runs if a spec in it is new, changed or gone, or reads a changed fact of another spec. New values come from the full build.

| Rule | Units run, median | Specs in them, median | Units, sum | Specs, sum | `x12-e4` alone |
|---|---|---|---|---|---|
| G0 | 2 | 173 | 257 | 40,146 | 148 units, 28,363 specs |
| G3 lowest | 1 | 279 | 97 | 24,154 | 23 / 5,165 |
| G4 | 1 | 113 | 113 | 27,855 | 36 / 12,487 |
| G5 | 1 | 189 | 109 | 28,535 | 36 / 12,523 |

- With all facts about lambda-set members counted as read (too many), the sums are 49,045 (G0), 44,701, 36,404 and 37,165 specs.
- **The list of facts is not complete.** It misses 3 dirty units under G0, 1 under G3 lowest, 2 under G4 and G5, all but G0's in `x12-e4`; with lambda facts 1 each.
  The last one holds two `List.cons` wrappers; the other is `IR.Mono.Traverse`.
- **A large unit costs small edits:** `x13-e8` changes one spec in `IR.Mono` and runs 4,192 specs, against 151 final specs in its unit today.

## 3. What would change in the compiler (R for what is there, E for the rest)

- **`GenerateMlir/Units.elm`:** `homeOf` (which today takes the module of the global) would return the home by key. `plan` needs the import graph and each spec's key modules.
  Both exist before code generation: `MemberNames` already names every member of a key. My dump code (`src/`, `placementRows`) lists them.
- **Buckets can stay** *inside* a home for fragments: with the 256 limit G5 has 493 fragments, G4 686, today 553. The passes would go by home, the fragments by bucket.
- **Symbols do not change:** they are hashes of keys. The unit's name is part of the fragment key, so **every cached fragment is lost once**.
- **State file:** its sections are per defining module. They can stay so with a map from spec to home, or move to homes.
- **`MonoOpt/AbiCloning.elm`:** no direct call to a closure outside what the caller sees. This changes the generated code, for 191 calls here.
- **Warm = clean (E):** the home is a function of the key and the import graph only, not of the callers or the order of work. Under G5 the import graph must be that of all modules in the build.

## 4. What the order buys, and what still breaks it

**With the order, and without those 191 calls,** late passes could go through the units bottom-up once, reading stored facts of lower units, and stop where these do not change. Cycles are settled inside a unit. No rounds.

**Facts that still flow the other way:**

| Fact | Evidence | Way out (E) |
|---|---|---|
| Closures of a lambda-set member in other units (R42, "all copies agree") | M: the 191 calls above; and 3,726 of 73,593 (reader, member) pairs have a closure outside what the reader sees (998 members); 866 of 3,646 pairs for inlined copies | use only closures the reader sees, else leave the call indirect |
| Which specs are alive | R: work loop, two prunes | one top-down pass first |
| `$hashed`: callers decide (CGEN_098) | M: 6 specs hold such a call; 11,395 could be affected | same top-down pass |
| Types that kernels see, meets (R29) | R | whole-program step, as in the plan |
| Arity of a member: known only if every spec agrees | M: for 89,356 of 140,292 (reader, function) pairs some spec of the function is outside what the reader sees | decide from the type, or whole-program step |

So it is one pass down and one up, plus the plan's whole-program decisions. It is not "import order and nothing else".

**The unit graph is deep:** 35 levels; the longest chain holds 11,338 (G4) or 12,168 (G5) of 54,252 specs, so at best about 4.5 times faster in parallel (E).

## 5. What would be lost

- **Balance.** 38 homes have more than 256 final specs and hold over half of all (G4 23,120, G5 23,944 of 44,646). The largest has 3,606; today's largest has 397.
- **Place.** 35,481 of 54,252 specs leave their defining module (G5). `List` keeps about 1,207 of 12,800.
- **Sharing between projects gets no worse, perhaps better (E).** Today 53 of 207 package units (1,668 specs) hold nothing of the program.
  With G5, 75 units are pure and only 1 is mixed (M); 6,023 final specs have keys that name only packages. No second project was built.

## 6. Changes proposed to `/work/plans/per-module-work-skipping.md`

1. Keep today's units. Do not add regrouping as a stage.
2. Take t6's per-spec, per-pass keys first: they remove the rounds without it. Regrouping then matters only for the *order* in which facts such as `$sret` settle, and for wide edits.
3. Rule 5 stays under any grouping. Say so, so nobody expects a grouping to remove it.
4. Add under "Risks" or a follow-up: "An order of units exists: home = the lowest module that sees every module in the spec's key. Needs direct lambda calls (R42) limited to closures the caller sees."
5. If it is taken up later: a check in the test build that no reference leaves *seen(s)*. It is cheap and would catch a new pass that breaks the rule.

## 7. Not verified

- The key runs of the 27 edits were queued but cancelled: they went beyond the one base run allowed and would have held the shared lock for long.
- What leaving 191 calls indirect costs in speed.
- No compiler was built with another grouping. No time, bundle or cache hit was measured.
- That warm equals clean is argued, not tested.
- The import graph and "has a type variable" (used by G3) come from scripts that read the source text, not from the compiler.
- One program at scale. The small ones have at most 110 specs.

## 8. Files

`src/` private compiler copy with the dump; `place.py`, `evalr.py` rules; `viol.py`, `light.py`, `lamedges.py`, `g7.py` checks; `churn.py`, `wave.py`, `newkeys.py`, `impsens.py` edits; outputs `*.txt`. Data of `t6-organize` and `t8-registry` was read.
**A slip:** an early run of `churn.py` wrote two cache files into another track's folder, `t6-organize/dump/x13-e6/b.pickle` and `x13-e7/b.pickle`. They are what t6's own loader would write. I did not delete them; at the end of my work they were gone. After that I wrote only to my own folder.
