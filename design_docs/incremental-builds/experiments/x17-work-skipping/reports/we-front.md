# we-front: how much of the front and the tail can follow the edit?

P machine, optimized mode, one run each, frozen compiler workload. **M** = measured, **R** = read in the source, **E** = estimated.
Status of each piece: **built and measured**, **probe** (timed beside the build, result not used), **only read**.

## 0. Answer

| Piece | Status | Off | On (`nl-e1`) | Correct? |
|---|---|---|---|---|
| Typed load, ids, pre-mono passes, setup: per module, bodies on demand | built and measured | 1.87 s | **0.47 s** | yes in the last version: 27 edits, none, clean build, 136 small programs. Two earlier errors gave WRONG bundles that the 27 edits did not show (section 1) |
| Trailer and replay: descriptor pool looked up as one | built and measured | 0.59 s | **0.09 s** | yes, the same runs |
| State file read by need | probe | load and loop 3.0 s | index 0.06 s, plus 0.09 s for the 3 sections worked on | not built into the build |
| First key without positions (t2's tree) | built and measured | about 20 s | `x13-e1` **0.53 s**, `x12-e9` **4.0 s** | yes, 7 builds |

All of my trees are from before the rebase of Dec 28. Compare my "on" only with my "off", not with a compiler of the rebased source.

## 1. Typed graph, ids, pre-mono passes (task 1)

**What crosses modules (R).** Nothing before monomorphization needs the *body* of another module. Read across modules:
- counters for type variables, lambdas and arrows;
- alias chains (definitions that are a bare global or kernel name) and the set of kernels so named;
- five facts per global for the eta expansion: arity before and after, cost class, alias cost class, is it a constructor;
- per global: kind, declared arity, links, annotation, signature; per module: unions, lambda names, uses of `Debug`.

After the work loop only interfaces, annotations, the type environment and lambda names are read. Bodies are read by the work loop
and by the signature inference, for the modules they work on: 0 (none), 1 (nl-e1), 21 (x12-e4), 25 (x13-e5) of 473 (M).

**Built.** A *front file* (1.4 MB in the second version, with about 4.0 MB of packages' bodies beside it; the sizes with the names added were not taken) holds for each module a stub of its artefact without bodies, those facts, lambda names, and the globals
its bodies name. A warm build decodes stubs, and whole artefacts only of changed modules. A body asked for later is decoded, numbered and
prepared then. "Not loaded" is a state of its own and never reads as "absent".
When facts of a global change, the modules that name it, directly or through aliases, are loaded whole too, until nothing is added.
A changed or new alias of a *kernel* loads everything (counts for the whole program).

| Phase, s (M) | `nl-e1` off | `nl-e1` on | `none` on |
|---|---|---|---|
| typed graph load | 0.84 | 0.33 | 0.33 |
| id assignment | 0.40 | 0.09 | 0.09 |
| pre-mono passes | 0.46 | 0.04 | 0.03 |
| setup | 0.18 | 0.02 | 0.02 |
| **sum** | **1.87** | **0.47** | **0.47** |

What is left: about 0.16 s reads and hashes all artefacts, 0.10 s decodes all stubs, 0.09 s numbers the stubs. All still go over every module.

**Two errors, both silent (M).** The second version passed all 27 edits, the clean build and 112 small programs with chains, and was WRONG.
Five edits (`x12-e4`, `x13-e4`, `x13-e5`, `x13-e7`, `x13-e10`) were right only because a later check failed and the build was redone whole.
1. *Users of a changed global were not found.* I looked in the dependency sets of the artefacts, which are written empty; only aliases were found.
   Cure: each entry of the front file stores the names its bodies use.
2. *"Not loaded" was read as "absent".* `cheapGlobalCall` in `PreMono/EtaExpand.elm` looked up a callee's arity without asking the stored facts. A changed
   definition made with `<<` or `>>` was then not expanded, since `composeL` was not loaded. Cure: one line. This was the error in the bundles: with
   cure 1 alone the same cases stayed wrong. Even an edit that changed no fact was wrong (`plain3`).

Before the cures 4 of the 9 `hole*` cases were wrong, and with cure 1 alone also 6 of the 15 `plain*` cases, all without a warning.
**For the plan: put `holes/` (24 programs) among the fixed cases, and compare part-loaded with whole-loaded results in a check.** I cannot rule out a third error of this kind.

**Last version, binary `front5` (M):** 27 edits, none and clean build: right md5, and **no warm build fell back**. 136 small programs, each with a chain edit, back, edit:
all equal to the same compiler's warm build with the pieces off, no fallback. Only `hole1`'s reference was itself compared with a clean build.

| Edit | Four steps on, s | Total on, s | Total off, s |
|---|---|---|---|
| none | 0.48 | 16.9 | 19.2 (first version's run) |
| `nl-e1` | 0.47 | 17.2 | 19.9 |
| `x13-e5` (24 more modules loaded whole) | 0.68 | 21.8 | 21.4 and 22.0 |
| `x12-e4` (21 modules compiled) | 1.69 | 44.3 | 44.9 and 45.8 |
| `x12-e9` | 0.80 | 20.8 | not run in this tree |

On `x13-e5` and `x12-e4` no gain in the total can be seen; the rest of those builds varies by more than the piece saves.
Memory: `nl-e1` 1.97 GB on, 2.43 off. **`x12-e4` 4.12 GB on, 3.02 and 3.69 off: not explained.**

## 2. State file by need (task 2)

**Who reads nodes.** A full build: every late pass reads all (R). A skipping build with fast registry passes (tree of `wa-merge`), `nl-e1` (M, printed by `a/`):

| Read for | Specs | Sections of 411 | MB of 22.6 |
|---|---|---|---|
| translated anew | 6 | 3 | 0.60 |
| the units made again | 142 | 3 | 0.60 |
| those and what they call, 3 levels, and donors of lambdas | 2,020 | 47 | 10.0 |
| witnesses for the representation choices | 2,203 | 131 | 13.1 |
| **together** | at most 4,220 of 55,600 | **157** | **16.3 (72 %)** |

Over 23 edits: 135 to 317 sections, 60 to 94 % of the bytes (`need.txt`). `x12-e4` gives up skipping and is not in it.

**Loading by SECTION is a dead end.** The same 2,200 or so witnesses are read after every edit and lie in 131 sections, `elm/core/List` (3.8 MB) among them.
Needed instead:
1. the facts of the witnesses stored, so that their nodes are not read (E: takes away most of 131 sections);
2. loading by SPEC, with an offset for each, since callees lie in the big library sections.

**Probe (M), `nl-e1`, against load 2.3 s and work loop 0.7 s (3.0 s) in the same tree:**

| Step | Time |
|---|---|
| index of all specs (key, name hash, static hash, calls; 2.6 MB): read, tables made, reachability | 0.061 s |
| the 3 sections worked on, up to 1,725 decoded nodes | 0.088 s |
| the 47 sections of the round, 29,795 nodes | 1.3 s |

So by spec about 0.3 to 0.4 s in place of 3.0 s (E: 4,220 nodes at the rate of the small load, plus the index).

**Later readers that block it (R):**
- the witnesses: `inputsFrom` reads their nodes;
- `chooseWith` looks at every node for constructors, `aliased` for bare aliases: a kind and a shape per spec in the index;
- the registry wants the TYPE of every spec: filing, merge, symbols. Needs key and name hash alone for specs that are not loaded;
- SpecIds are given by loading all specs in file order, and arrays are indexed by them;
- the bulk install decodes every node, and unions of custom types go over all sections.
I did not build it: it changes the loader, the registry and the skipping together.

## 3. Tail (task 3)
- Replay only registers the types of reused units; the trailer then makes a descriptor for each and finds all of them in the cache (R).
- Built: each unit's record has a hash per type. One key covers all these hashes, the runtime's types and the layouts of all types. On a hit the
  32 pool units are taken directly, and types are not even decoded.
- M: trailer 0.23 to 0.00, replay 0.36 to 0.09 s. Missed when a type is new (`nl-e5` 0.49, `x13-e11` 0.51) and in `x12-e4` (0.40): there the trailer costs more than before (0.23), and with the replay about the same in sum. A key per bucket would cure that (not built).
- Cache lookup stays 0.35 s: it reads and hashes 24 MB of fragments, because the output is one file. Only another form of output avoids it (R).
- The hash per type is 52 bits. A collision would be silent here; use both lanes in a real version.

## 4. First key without positions (task 4; tree `t2-keys/src-eco2` unchanged)

| Edit | Wall (M) | Before | Ends early |
|---|---|---|---|
| none | 0.51 s | 19.2 | yes |
| `x13-e1`, comment | **0.53 s** | about 20 | yes |
| `ws1`, blank lines (mine) | **0.60 s** | about 20 | yes |
| `x12-e9`, comment in the largest module | **4.0 s** | about 23 | yes; 3.0 s is compiling that module |
| `x12-e6`, unused function | 19.7 s | 19.5 | no, needs t1's second check |
| `nl-e1` | 20.5 s | 19.9 | no |

- Cost: the artefact of each compiled module is written once more without positions: 1 to 17 ms, 0.56 s for the largest, about 6 s of 107 s in a clean build. That is too much for a clean build; hash while encoding instead.
- Nothing in the output depends on source positions: `Debug.todo` and crashes take their message only, and no source region reaches the code generation (R); the bundles are equal (M).

## 5. `nl-e1` with the pieces on

M: 19.9 s off, **17.2 s** on (no skipping of late passes in my tree). For the merged tree my pieces were NOT run in it; E:

| Step | Merged tree, M | With mine, E | And state by spec, E |
|---|---|---|---|
| dependency check, parse, check | 0.33 | 0.33 | 0.33 |
| typed load to setup | 1.89 | 0.47 | 0.47 |
| signatures | 0.12 | 0.12 | 0.12 |
| state load and work loop | 2.98 | 2.98 | 0.35 |
| registry passes, reachable | 0.77 | 0.77 | 0.77 |
| state write, checks | 0.30 | 0.30 | 0.30 |
| choices and late passes, skipping | 1.4 | 1.4 | 1.4 |
| code generation: lookup / replay and trailer / rest | 0.37 / 0.57 / 0.09 | 0.37 / 0.09 / 0.09 | 0.37 / 0.09 / 0.09 |
| not in a phase | 0.47 | 0.47 | 0.47 |
| **total** | **9.4** (sum 9.3) | **7.4** | **4.8** |

**Honest floor: about 4.8 s, not below, with what is designed so far.** It assumes that the witnesses' facts are stored, that loading works by spec, and that the
registry works without the types of specs that are not loaded. Below that only the choices, the registry passes and the single output file are left to shrink.

## 6. Changes to the plan
1. Front per module: worth about 1.4 s, but the piece with the most ways to be silently wrong; store the names used per module in the artefact or front file; never trust its dependency sets.
2. Tail: small change, about 0.5 s, independent of the rest. Take it early.
3. State file: plan for loading by spec, not by section, and put the witnesses' facts beside the choices first.
4. Key without positions: take it, hash while encoding.
5. Give each compiler generation its own `ECO_HOME`: artefact formats 9 and 11 overwrote each other in the shared one.

## 7. Not verified, and mistakes
- The front pieces were never run together with skipping (`wa-merge`), nor with ports and flags at full size, nor with `Debug` policies.
- A chain of full-size builds was not run; chains of three were run on the small programs.
- `x12-e4` was not in the measurement of section 2.
- One probe (`probeall`, all 157 sections) crashed: I used a setting that is also a dump file name. No number from it.
- My first task 4 runs were spoilt by the rebase (all 325 modules compiled again) and one by a run of mine left waiting; both thrown away and repeated.
- While stopping my queue I ran a full-size compile for 8 s WITHOUT the build lock (Dec 29, 00:22:53 to 00:23:01), beside `wa-merge`'s `g-2-x12-e4-full`. The time of that run is not clean. Coordinator told; `b.sh` corrected.
- "Off" and "on" were run at different times, with other tracks' small programs beside them. One run each.
