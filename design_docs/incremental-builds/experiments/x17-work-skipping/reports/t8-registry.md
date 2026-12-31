# t8-registry: can the registry passes be made proportional to the edit?

All timings: P machine, optimized mode, one run each, frozen compiler workload. M = measured, R = read, E = estimated.
"Today" = `/work/compiler/src` built with extra timers (`w/src`, logs `r/log/c1*.log`). Its bundles have the md5 of the
full builds in `pm/log/all2.txt` for all 6 edits tried. NOTE: the ready-built `$BOOT_ECO` is an OLDER compiler than
`/work/compiler/src` (it prints a stage the source no longer has, and its bundle differs: 00031acdc315, not
25bdda214fc1). Do not use it as "today's compiler" for md5 or timing.

## Answer
Not proportional to the edit, but small enough: **3.40 s to 0.75 s after `nl-e1`** and 3.42 to 0.75 s without an edit (M,
sum of the pass timers; checks and state file write not counted). The whole build with the new path takes 18.7 s against
21.2 s with the old path of the same binary (M, one run each). The bundle is right on **27 of 27 edits**, and a chain of
four edits ends in the state file of the clean build, byte for byte. No facts, rings or rounds are needed.

Most of the 3.4 s is work for nothing: walking all types to find 54 nodes, settling 54,252 rows of which 2 can change,
collecting 396,103 types that are 6,599.

## 1. The passes: input, output, readers, shape, time
Sizes for the unedited workload: 55,596 live specs, 411 sections, 70,380 members, 1,344 specs merged away (M).

| Pass (time after nl-e1, M) | In | Out | Read later by | Shape |
|---|---|---|---|---|
| contributions: customs, 970 ms | every type in every node | 396,103 custom types (layouts, repeats between specs) | only prune's constructor shapes | (a) map (`Contribution.elm:75`), then (b) plain union |
| contributions: refs 43, closures 28 ms | nodes | 173,160 refs (120,155 distinct); 49,929 closures | merge, call edges; closure settle | (a) |
| settle: constructor rows, 25 ms | registry row, "is a constructor" | 8,406 of 9,925 rows change | everything after | (a) |
| settle: successors, twice, 141+130 ms | row, member keys, declared arities | **0 rows changed** | " | (a) per row given the definitions; may mint members |
| settle: homes, 88 ms | closures | 44,246 members, 11,180 cells | next pass | (b), and each member's closures lie in ONE section (0 of 44,246 in more) |
| settle: closure results, 239 ms | rows, homes | **0 rows changed** | " | (a) per row given the homes |
| merge: classes 276, rename 58 ms | rows, filing keys | 1,344 victims | refs, nodes | (a) per SECTION: equal key means equal global means same home; ties in (d) |
| assemble: origins 156, edges 21 ms | member table; refs | 70k origins; edges; two bit sets | origins: AbiCloning, MemberArity, Borrow. Edges: inliner's recursion test. Bit sets: **nobody** (R) | (a) per member |
| prune: live, 16 ms | edges, roots | live set (removes 0 here) | all | (c) reachability |
| prune: custom types 65, shapes 47 ms | customs of live specs | 6,599 shape entries | representation, codegen | (b), then (c) closure over field types |
| prune: close nodes, 532 ms | every type in every node | **54 nodes** change | all | (a) |
| naming: tables 48, members 184, specs 331 ms | members, rows | 70k + 54k hashes, symbols | all | (a) by content; (d) only for clashing symbols, and a clash is a crash (`MemberNames.elm:166`) |
| checks: stage arity 42, Dynamic 91, others 0 ms | nodes | nothing or an error | - | (a) |

So nothing here is a global fixpoint except liveness (16 ms) and the closure of shapes over field types (47 ms), and
both are cheap enough to do anew. Settling is not a fixpoint: the four passes run once each, in a fixed order.

**Three findings about wasted work (M):**
- Only **2** of 54,252 rows contain a set variable (`LVar`). The last three settle passes and the homes can only write
  to an `LVar` (R, `Monomorphize.elm`, `succType`, `rewrite`), so 0.6 s goes by for 2 rows.
- Only **54** nodes have an open number. Finding them by walking all types costs 0.53 s.
- 396,103 custom types are collected per spec, each with a normalised layout key. Per section it is 32,348, in all 6,599.

## 2. How much of the output an edit changes (M; `cmp.py`, stable names; only the dumps of none and nl-e1 are kept)
Rows: spec = symbol, filing key, effect and use bits, hash of the symbols it refers to.

| Edit | Spec rows gone / new, in homes | Symbols gone / new | Shapes | Member homes gone / new |
|---|---|---|---|---|
| nl-e1 | 2 / 6, 3 | 0 / 4 | 0 | 0 / 3 |
| nl-e4 | 1 / 6, 2 | 0 / 5 | 0 | 0 / 3 |
| nl-e5 | 1 / 2, 1 | 0 / 1 | 1 | 0 |
| x13-e5 | 176 / 184, 27 | 4 / 12 | 0 | 0 / 5 |
| x12-e4 | 1,627 / 1,627, 39 | 1,611 / 1,611 | 53 | 1,326 / 1,326 |

of 54,252 spec rows, 6,599 shapes and 44,246 homes. The number merged away stays 1,344 in the edits checked (none, nl-e1,
x12-e4). The member hash table only grew (43 to 2,409 entries): a stale record of the old file still files its members
though nothing uses them. So the table is larger than a clean build's; harmless today, since it is only looked up by id,
but a table compared or written out must be restricted to live members.

## 3. Can a contribution be removed?
- **customs to shapes: today no.** A plain union that forgets who contributed. With one list per section it needs no
  counts: drop the section's list, take the new one, union again (32,348 entries). A contributor list "layout: sections"
  would have the same 32,348 pairs. Making the union and the shapes again costs about 80 ms, so patching is not worth it.
- **homes:** a union per member without contributors, but every member has exactly one section. Replace the section's
  members whole. No contributor list.
- **merge:** per section, 1,344 (victim, kept) pairs in all.
- **refs:** by spec, replaced with it. **Value-used, effects:** unread; drop them.
- **Shapes over field types:** a type may be there only through another's field. Do not remove; close again (47 ms).

So the plan's "Adds" need contributors for *kernel-visible types and meets* (another pass), not for any table here.

## 4. Numbers given in build order
| Number | Given | Who depends on it | Can an unchanged section keep it? |
|---|---|---|---|
| SpecId | loading files the specs of all sections in file order (`SpecState.load`), then new ones | arrays of the registry and graph, refs in nodes | same file: same ids. After an edit inserted a spec, all later ids shift in the NEXT build |
| member id | order of the rows read, above the source lambdas' ids (`nextMemberId`) | sets inside types, all member tables | no: one more lambda in the front end shifts all |
| closure number (`lambdaCounter`) | order of installing | nodes; names go by owner and place | no |
| type variable id | order of opening | open types only | not needed |

No number reaches the output: NAME_001, the shuffles in `test.shuffle*`, and the store itself holds none. What the merge
takes from SpecIds is only the choice between two filing keys that render alike (`canonicalMergeRemap`); that happened
0 times (`mergeTies=0`). With numbers kept from build to build, that tie would depend on history and break "equal to a
clean build", silently: `mergeTies` is counted but does not stop a build, while a clash of symbols does.
**Rule needed:** a tie must stop the skipping (or be broken by the 128-bit filing key, which is stable).
Keeping numbers stable is possible (reserve a range per section), but it is not needed for the savings below. It pays only
when sections are no longer read at all (stage 5).

## 5. Where prune's and naming's time goes
Prune, 0.66 s: closing nodes 0.53, custom types 0.065, shapes 0.047, liveness **0.016**. So it is not the liveness.
Naming, 0.56 s: member hashes 0.18, spec hashes and the clash table 0.33, inverting tables 0.05. Hashes depend on content
alone and can be stored: 8 bytes a spec, 8 bytes a member row, 1.16 MB in all (state file 21.4 to 22.6 MB, +5 %, M).

## 6. The prototype (`f/src`; first version `f/src-f1`; made by `instr.py`, `fast.py`, `fast.elm`, `f2.py`)
Switched on by `test.loopSample` = 1, for warm builds. The old path stays in the same binary.
- **Stored:** in each section the name hash of each spec (-1 if its type has an `LVar`, or it was merged away) and the hash
  of each member row. The file is written after naming instead of before settling. Copied sections carry them along.
- **Derived from the stored records without a node and without a format change:** refs (`Body.specs`); "has no type
  variable" (no row of the record is `VOpen`), which skips the closing; which specs hold a closure of a given member (a
  record links a member row only for that); the custom types (rows of tag 11 of a section all of whose specs are taken).
- **Nodes are read** only for specs that were translated, share a section with one that was, or have open type variables.
- **Settle** only rows with an `LVar`, and look for closures only of the members those rows name (7 members, 3 specs).
- **Merge** by the 52-bit name hash; the old choice of the kept spec is made only for classes of two or more. If two keys
  share a hash the build stops (a real version must fall back). Only nodes that refer to a merged spec are renamed.

**Correctness (M):** all 27 edits, bundle md5 equal to the full builds of `pm/log/all2.txt` (other compiler, skipping off;
the old path of my own binaries gives the same md5 for the edits I ran it on). See `python3 verdict.py`, `slot-A/B/C.txt`. In a chain
(clean, nl-e1, x13-e5, x12-e4, back to no edit; caches passed on) every bundle was right, and the last state file had the
md5 of the clean build's (e76b7b3e1d05). The old and the new path write the same state file for nl-e1.

**Time of the registry passes (M, ms):**

| Edit | Today | Prototype |
|---|---|---|
| none | 3,415 | 746 |
| nl-e1 | 3,398 (3,620 in the prototype's binary) | 750 |
| 22 other edits | not run | 680 to 752 |
| x12-e2 / x13-e5 / x13-e4 | - / 3,508 / - | 799 / 795 / 966 |
| x12-e4 | 3,501 | 1,651 |

It never lost time. On x12-e4 it reads the nodes of 39 changed sections. (That build as a whole took 47.5 s against
46.1 to 46.4 s; the difference is outside these passes, and I did not look into it.)

**What is left after nl-e1 (M, ms):** member origins 164, record lists 126, settle 84, constructor shapes 58, merge
classes 55, name tables 46, parts of the others 40, symbols 40, edges and liveness 38, custom types 34, rename 23, close
nodes 23, names 19. Each still goes over all specs or members, but over integers and not over types.
The first version (`f/src-f1`) had 888 ms; the second reads the filing keys of merge classes only, builds no inverse
member table for settling, and makes the hashes to store only for sections that are written.

## 7. What it could become, in which order
| Step | From to, after nl-e1 | Basis |
|---|---|---|
| 1. No format change: settle only rows with an `LVar`; close only records with a type variable; custom types by section; rename only nodes that refer to a merged spec; find closures through the member rows | 3.4 to about 1.2 s | E, from the split timers |
| 2. Store name and member hashes; write the state file after naming | to 0.75 s | M (steps 1 and 2 together) |
| 3. Member origins on demand or stored (0.16); make the record lists while loading (0.12, may only move); share the inverse member table (0.05) | to about 0.45 s | E |
| 4. Persistent numbers and patched tables, so that nothing goes over all specs | to under 0.1 s | E; only with stage 5, since loading fills the same tables anew |

Step 1's first two items also help a **clean** build: the `LVar` filter needs no records at all (0.5 s,
E), and the walk for open numbers can be asked of the encoder. Step 4 is not worth doing before stage 5.
The checks (0.14 s) are maps over nodes and a taken record passed them before, so they could be limited to translated
specs (stage arity) and to changed specs or types (Dynamic, which reads the shapes) (E, not tried).
**Overlap:** track t1 (loading) reads the same records; "record lists" belongs there. Once nodes are no longer decoded,
step 1 is a condition for that, not only a saving: today customs, closing and renaming read every node.

## What would make it unsafe
1. **A name stored for a row that settling can change.** Only rows without `LVar` may have one. Constructor rows are fine:
   they are widened from their own type. If a new settle pass writes anywhere else, this breaks without an error. State it
   as an invariant beside the settle passes.
2. **The custom types taken from rows can be too many:** a section's rows also hold filing types and the types that qualify
   members. For nl-e1 the shapes were exactly equal (M), but that is no proof. Store the list explicitly (32,348 row
   numbers, about 0.1 MB, E), or define the clean build's set the same way.
3. **Merged specs** count for the custom types in the prototype, and do not today. 337 of the 1,344 differ in body from (`mergeBodiesDiffer`)
   the kept spec; I did not look at how. Same remedy as 2.
4. **Ties in the merge** (section 4) and **two keys with one hash** (fall back, do not stop).
5. **The set of live specs after the merge** can be smaller than before it (a spec only a merged body refers to). Here it
   is not (0 specs), so this path is untested. The prototype finds liveness anew.
6. **Dropped:** `specHasEffects` is left empty and `mergeBodiesDiffer` is 0 in the prototype. Neither is read (R).

## Changes proposed to the plan
- Move this out of stage 4. It needs none of stages 1 to 3 (no facts, no rings, no rounds) and no part list: do it **first**,
  as a stage of its own. Stage 3 then has a cheaper base to beat, so its limit has to be measured again.
- Drop "settles, merge" from what needs "Adds"; say that merge and homes are per section.
- Add the rule on ties, and points 1 to 3 above.
- Correct "liveness 0.08 s": over stored edges it is 0.016 s (M). The 0.08 s is `reachable specs`, which walks nodes.

## Not verified
- One run per number; no test suite was run. Development mode, a damaged file, the JS build of the compiler: not tried.
- Tables were compared entry by entry (`dumpf-nl-e1.tsv`) for nl-e1 only; the other edits by bundle md5.
- No edit has a merge tie, a hash clash or a spec that dies with the merge.
