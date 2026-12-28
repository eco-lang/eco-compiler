# Track `codegen`: what an output unit depends on (ids `CG-`), 2026-12-27

Paths: `GM/` = `/work/compiler/src/Compiler/GenerateMlir/`, `MO/` = `/work/compiler/src/Compiler/MonoOpt/`, `SN` = `/work/compiler/src/Compiler/IR/Mono/StableNames.elm`.
Marks: **PROVED** = I built it and saw it (small case, or a dump pair of the compiler's own source). **READ** = file and line. **SUSPECTED** = neither.
Words: *spec* = one definition at one type. *Unit* = what is generated and cached as a whole: a bucket of a module's specs, or a pool unit. *Fragment* = the bytes of a unit.
Redo levels: M module compiled, S spec translated, U unit generated, B back-end input changed (fragment bytes differ). I did not look at what the back end then reuses.

Evidence: `/tmp/rel/codegen/cases*.py` (cases), `out/` (results), `abc.py`, `agg.py`, `names.py`, `x12b.py`, `one.py` (comparison scripts).
"The 21 edits" are the clean dumps in `/tmp/ic/scale/dumps`: base and 21 edits of the compiler's own source, all caches off, so every unit has all its rows.

## 1. Most important findings

1. **How much of a regenerated unit is needed?** Over 20 edits (without x12-e4): 114 units generated again, holding 17,289 functions and other ops; at most 665 (3.8 %) differ. 21 units (18 %) are byte-identical. 17 change only because a spec joined or left.
2. **Symbols carry the whole type, and that is the largest cause of needless change.** x12-e4 (one record field added) regenerates 138 units. 2,394 functions differ; 2,375 of them only in hashes inside names. 17 functions in 4 units really differ.
3. **A `let` in Z can change the code of X with no import path between them**, through one or two workers of functions neither edit touches (CG-4, CG-6; both PROVED).
4. **Two attributes that nothing reads change code**: `eco.logical_*_types` (type shape) and `constructor` (constructor name). Dropping them is a free gain (CG-10, CG-11).
5. **A closure's number is its position in its owner**, so a closure added earlier renames later ones and changes `List.map` in `elm/core` (CG-3, PROVED).
6. **One more live spec can split a module in two**: it moves about half of its specs. `Compiler.IR.Source` has 252 counted specs, so five more would split it (CG-15, PROVED on a small case).
7. The slice is never too narrow in these data: with an equal key, no fragment differs in any of the 21 edits. It is too wide in 21 of 252 units.
8. A too-wide slice costs generation only, since the fragment is the same. A name that carries too much changes the bytes, so its cost goes on into the back end. Names matter more.

## 2. Relations

Kinds: E essential, O optimisation, R representation, A artificial. "No path" = X and Y do not import each other, directly or indirectly.

| id | relation (X <= Y) | path | trigger edit -> what is redone | kind | stabiliser and its cost | mark, file:line | old id |
|---|---|---|---|---|---|---|---|
| CG-1 | a caller's bytes <= the full type of the callee, as a hash in its symbol (field names and lambda-set members included) | direct; shared type | rename or add a record field; change which function a callback can be -> S and U of all specs at that type, U+B of all callers | A | import table per unit, names bound when linking (3.1) | PROVED x12-e4, `field_rename`; `SN:83,496`, `GM/Slices.elm:1214` | G-31 |
| CG-2 | the bucket of a spec <= its symbol | as CG-1 | rename -> spec moves to another unit; at least 296 of 1,331 in x12-e4. Both units U+B | A | choose the bucket by name without type: all instances of `List.map` then share one bucket | PROVED x12-e4; `GM/Units.elm:153` | new |
| CG-3 | a reference to a closure <= its ordinal in the owner's final body | direct or shared lambda-set member | add a closure before it in Y -> U+B of each spec that names it, such as `List.map` in `elm/core` | A | 3.2 | PROVED `lambda_ord3`; `SN:696,759` | G-8 (changed) |
| CG-4 | X's call of `f` <= does `f` have `$sret` / `$psplit`; that <= any caller in the program | no path | (i) Z takes a result of `f` apart in a `let` -> `f` gets `$sret` and loses `$psplit` -> X, which passed pieces, allocates tuples again: U+B of f, X | O | decide from the callee alone; costs unused workers (3.3) | PROVED `psplit_lost2`; `GM/StructReturn.elm` `promoted`, `GM/ParamSplit.elm:462-491` | G-35, 37, 38, 40 |
| CG-5 | `$sret` of `f` <= `$sret` of the functions `f` returns the result of | through n callees | a callee's leaf stops being a tuple, or its last `let` caller goes -> `f` loses it, and so on up. U+B along the chain | O | without callers in the rule it is a summary from callee to caller; the greatest fixpoint is unique | READ `GM/StructReturn.elm` `greatest` | G-36 |
| CG-6 | `$psplit` of `h` <= `$sret` of `g`, where some X calls `h (g x)` | no path, 2 steps | (ii) Z takes a result of `g` apart -> g gets `$sret` -> `h` gets `$psplit` -> U+B of g, h, X | O | as CG-4 | PROVED `psplit_gained`; `GM/ParamSplit.elm:623`, `GM/Expr.elm:3811` | G-38, 39 |
| CG-7 | whether X allocates a tuple it built <= `$psplit` of the function it passes it to | direct | that worker appears or goes -> U+B of X | O | as CG-4 | READ `GM/Expr.elm:7049,5609,7105,7432` | G-39 |
| CG-8 | `$hashed` worker of `f` <= who calls `Hash.hashed (f ..)`, and `f` having no `$sret`/`$psplit` | no path | such a call appears, or a `let` elsewhere gives `f` `$sret` -> U+B of f and its hashing callers | O | as CG-4 | READ `GM/HashedSpine.elm:363-432` | new |
| CG-9 | X's bytes <= body of an arity-0 constant, copied in, through aliases | through n others | `K.size` 17 -> 18, `J.size = K.size * 3 + 1`: U+B of K, J and X; X does not import K | O | none needed for a real value change. Not copying ends it and costs a call | PROVED `const_thunk`; `GM/ConstThunks.elm:151`, `GM/Expr.elm:816` | G-34 |
| CG-9b | copied or called <= size of the constant (24 nodes) | direct | 25th node -> every user flips from copy to call, equal value | O | none; any limit does this | PROVED `const_thunk_limit`; `GM/ConstThunks.elm:90,300` | G-34 |
| CG-10 | signature annotation of a function <= shape of record and one-constructor types it only passes on | shared type | add a field, or a second constructor -> U+B of every spec with the type in its signature | A | drop the attribute: no reader (3.4) | PROVED `single2multi`, `single_field`; `GM/LogicalTypes.elm:136,261` | G-47 (part) |
| CG-11 | bytes of a construct <= constructor name | shared type | rename a constructor -> U+B where it is built | A | drop the attribute outside debug dumps | PROVED `ctor_rename_built`; `GM/Ops.elm:364,567`; `Ops.td:1159` "for readability only" | G-47 (part) |
| CG-12 | tags, field positions, slot kinds, null words <= type declaration and program-wide representation | shared type | reorder or add constructors; a type stops being nullable -> U+B of the specs that build or take apart | R | none within the layout. Field order by name makes an added field shift others; order by declaration would not help callers either | PROVED `order_swap`, r2, x12-e4; `GM/Patterns.elm:1006-1152`, `GM/Layouts.elm` | G-32, 33, 47 |
| CG-13 | slice of X <= layout of every type mentioned in X or in a callee's signature | shared type | add a constructor -> U, bytes identical in units that only pass it on | A | 3.5 | PROVED `multi_add`, `ctor_rename`, `order_swap`, r1, nl-e5; `GM/Slices.elm:842,987` | false miss of x14 |
| CG-14 | slice of X <= all rows of every referenced spec, used or not | no path possible | Z takes a result of `f` apart; X stores results, or only gives `f` to `List.map` -> U of X and of `List.map`, identical | A | hash per use, not per callee (3.5) | PROVED `sret_let`, `tmpl_cb`; `GM/Slices.elm:500,1049` | new |
| CG-15 | unit membership and label <= number of live specs of the module (`k*256`) | no path | 257th live spec -> about half of the specs move; both units U+B | A | cut by content instead of count (3.6) | PROVED `bucket`; `GM/Units.elm:119,153` | N10 |
| CG-16 | the other specs of a unit <= any spec in it changes, joins or leaves | share a bucket | any -> U of all of them | A | per-spec fragments, or smaller buckets: more tables and files | PROVED: 11,453 specs regenerated for 567 changed or new; `GM/Backend.elm:1453` | new |
| CG-17 | unit of a package <= a new type used by any module | share a bucket | X first uses `List.reverse` on a new type -> U+B of one `elm/core:List` unit per new instance (nl-e4: 4 of its 5 units) | A | as CG-16, or keep instances in the unit of the asker | PROVED nl-e4, `accessor` | new |
| CG-18 | hoisted constants <= other constants in the same of 4 pool units | same hash | edit a constant list in Y -> U of the pool unit it leaves and the one it enters | A | as CG-16 | PROVED `hoist_share`; `GM/Units.elm` pools | G-28 (now on) |
| CG-19 | name of a hoist <= other hoists with equal text but unequal bodies (`_0`, `_1`) | same content | add one in Y -> name used by Z changes | A | make equal content compare equal | PROVED earlier (`review-sound.md` 2.3), not repeated; `MO/CafHoist.elm:621` | N9 |
| CG-20 | a type descriptor unit <= any type in its bucket, 32 buckets | shared type; same hash | change constructors, their names or fields of a type that has a descriptor -> U+B of that pool unit only | R (content), A (sharing) | names do not contain the content, so users do not change: already good | PROVED `ctor_rename`, `multi_add`; `GM/TypeTable.elm:1097`, `GM/Backend.elm:2244` | G-45 (cured) |
| CG-21 | slice of a caller of `Bytes.encode` <= bodies of every copyable spec it reaches | through n others | change such a body that no encoder uses -> U, identical | A | collect only what `Reify` looked at | PROVED `bytes_other`; `GM/Slices.elm:426,1307` | G-41 (part) |
| CG-22 | fused encoder <= bodies of the functions its argument calls; also whether they lie on a call cycle | through n others | edit such a body, or make it recursive through a third module -> U+B | O | only by not fusing across functions | READ `GM/Expr.elm:3500`, `MO/InlineSimplify.elm:180-230` | G-41 |
| CG-23 | call form of X <= callee's arity, ABI types, constructor or enum kind | direct | arity or Int/boxed change -> U+B | E | true interface | READ `GM/Expr.elm:797-870`, `GM/Slices.elm:1198` | G-30, 32, 33 |
| CG-24 | a List function's template <= the one closure it can get, and that closure's capture types | shared lambda-set member | change the closure's captures or name (CG-3) -> U+B of the List spec | O | the callback is really built in; only the name is artificial | PROVED `lambda_ord3`; `MO/ListTemplate.elm:366`, `GM/Functions.elm:944` | G-19 (part) |
| CG-25 | List template dropped <= the List spec has `$sret` or `$psplit` | no path | a `let` elsewhere binds such a result -> U+B of the List spec | O | as CG-4 | READ `GM/Functions.elm:946` | new |
| CG-26 | target of a direct call or template <= least forwarder symbol in the program | no path | see `opt` track | A | see there | PROVED earlier (`review-sound.md` 2.2), not repeated; `MO/AbiCloning.elm:1161` | N8 |
| CG-27 | slice <= local, parameter and field names | direct (own body); inlined callee | rename a parameter -> U, identical | A | number locals by first use, as `$ka<n>` is now | PROVED `local_rename`, x12-e5; `GM/Slices.elm:722` | new |
| CG-28 | unit of `X_caf` <= its owner is live | same module | owner pruned -> the `_caf` moves | A | always use the owner's bucket, live or not; no cost | READ `GM/Units.elm:205-290` | N11 |
| CG-29 | link unit <= main, ports, flags type, set of effect managers | whole program | a port or manager is added -> link unit U+B. It is generated in every build | E | none needed; it is small | READ `GM/Backend.elm:590`, `GM/Functions.elm:151-300` | - |
| CG-30 | the build fails <= two units disagree on a kernel declaration, a symbol hash clashes, or two members have one closure kind | whole program | a use in Y makes a crash that names X | A | report as an error with both places | READ `GM/Context.elm:1133`, `GM/Backend.elm:1748`, `SN:630`, `MO/AbiCloning.elm:3316` | G-46 (part), N12 |
| CG-31 | lowering chosen by package and name of the callee | direct | needs a change of package | E | none | READ `GM/Expr.elm:3637,4260` | G-42 |
| CG-32 | every slice <= the compiler binary and its settings (stamp) | whole program | new compiler or option -> everything | E | safe and intended | READ `GM/Slices.elm:134` | - |

### Components of the slice

| part | contents | wider than generation reads? |
|---|---|---|
| c1 | the spec's node: callee and closure symbols, types with layout, names, call facts | Yes: layouts of types only passed on (CG-13), names (CG-27), constructor names where nothing is built |
| c2 | symbol, unit label, is-main | The label only selects the unit. A move changes the slice without changing the code (CG-15) |
| c3 | the spec's own table rows | No case found |
| c4 | for each referenced spec: symbol, full signature with layouts, all rows | Yes, the widest part (CG-13, CG-14). Code uses arity, ABI kinds and the one row that applies |
| c5 | the same for specs reached through rows; with `Bytes.encode`, all reachable copyable bodies | Yes (CG-21) |
| c5b | closure symbols | Follows CG-3 |

In the 21 edits, 96 of 603 changed slices belong to specs whose own functions stay the same; c1 is among the changed parts in 94 of them.

### Regenerated units per edit (PROVED, `out/agg.txt`)

| edit | units | identical | only join/leave | ops in them | ops that differ |
|---|---|---|---|---|---|
| nl-e4 (one expression) | 5 | 0 | 4 | 844 | 6 |
| nl-e5 (enum constructor added) | 6 | 4 | 0 | 1,075 | 5 |
| r1 (constructor added) | 11 | 9 | 0 | 2,631 | 30 |
| r2 (constructors added to two types) | 12 | 6 | 0 | 2,534 | 88 |
| r3 (new call cycle) | 14 | 0 | 0 | 2,604 | 98 |
| x13-e4 (a constant stops being an alias) | 14 | 0 | 0 | 1,101 | 190 |
| x13-e5 (an inlined function changes) | 34 | 0 | 8 | 4,888 | 208 |
| 13 others together | 18 | 2 | 5 | 1,612 | 40 |
| x12-e4 (record field added) | 138 | 0 | 104 | 27,770 | 2,394 |

Ops are compared as printed text with value numbers in it, so "differ" is an upper bound (r3: 98 as printed, 74 with values renumbered).

## 3. Explanations

### 3.1 Names that carry the type (CG-1, CG-2)
`Pass.go n t acc` only puts `t` in a list. Rename a field of `t`'s record type: `Pass.go`, `List.cons`, `List.foldl` and others get new symbols, and all callers change.
Case `field_rename`: 14 functions and descriptors differ, 3 once hashes in names are ignored.
A shorter hash (ABI only) does not work: two instances with equal ABI can have different bodies, so they need a rank, and a rank depends on the rest of the program.
**Cure:** refer to callees by index in a per-unit import table, and hash the body without the table. Names are bound when linking. Warm stays equal to clean.
**Cost:** a change of the fragment format, and the back end must either patch names in cached objects or compile with local aliases. It helps only if buckets do not follow the symbol either (CG-2).
Names that do *not* carry too much: type descriptors (`__eco_type_*` has type names and arguments, not the content) and hoists (content, apart from CG-19).
`_closure_kind` has code to emit it (`GM/Expr.elm:1254`) but occurs in none of 6,623 functions sampled from the self-compile, and I found no reader in `runtime/src/codegen`.

### 3.2 Closure numbers (CG-3)
`X.x` maps with a closure over a list. The edit adds another `List.filter` closure before it. The spec `List.map_$_2057003196614196` keeps its name and is not translated again, but its `callee` changes from `X_x_.._lambda_1$cap` to `.._lambda_2$cap`.
**Cures:** a content hash as name survives insertion, but then editing the closure's body changes its users, which today it does not. The import table of 3.1 cures both. Keeping old numbers from the last build breaks warm == clean.

### 3.3 Workers chosen by callers (CG-4 to CG-8, CG-25)
Case `psplit_lost2`: X has `[ F.f ( n, 1 ) 4, .. ]` and calls `F.f$psplit`. Z is edited to `let ( p, q ) = F.f ( n, 9 ) 3`. Now `F.f` has `$sret`, a spec cannot have both, and X builds the tuple and calls plain `F.f`. X gets slower because of Z.
Case `psplit_gained`: X has `H.h (F.g n 1) n`. Z starts to take a result of `F.g` apart. X then calls `F.g$sret` and `H.h$psplit`. F, H and X are not edited.
**Cure:** give a worker whenever the callee's body allows it. All facts then flow from callee to caller. Cost: workers nobody calls (their number was not measured), unless the linker drops them after they are compiled. An alternative is to put each worker in a unit of its own, so that the plain function's unit does not change.
Allowing both workers on one spec would end the loss in case (i), but not the relation.

### 3.4 Attributes nobody reads (CG-10, CG-11)
`Pass.go` gets `"custom:0:2:i:i"` for its parameter when T has one constructor and `"value"` when it has two. In `single2multi` 8 functions differ; without this attribute 3.
CGEN_065 in `/work/design_docs/invariants.csv` says the attribute has no consumer. A search of `/work/runtime/src` agrees: passes write it and the JVM path only lists it as known. The invariant and some `test/codegen` files would have to change with it.
On x12-e4 the gain is small (19 functions to 17), because names change there anyway. It counts for custom types, whose symbols do not contain their constructors.

### 3.5 Narrower slices (CG-13, CG-14, CG-21, CG-27)
Hash a layout only where a value is built, taken apart, compared or printed, and hash a callee's row only where the call can use it. After CG-10 is done, a signature needs only ABI kinds.
Risk: a slice that is too narrow gives wrong output, so each narrowing needs the existing check that compares regenerated units. Gain: 21 units in 20 edits, generation time only. An earlier trace (`trace.md`, not repeated) had 868 specs generated in about 0.14 s, so this is not urgent.

### 3.6 Cutting a module (CG-15)
Case `bucket`: 256 functions of `Big` are live; `C` calls `Big.f256`. `Big` is not edited, `Big#0` is generated again and `Big#1` is new.
**Cure:** sort the specs by symbol and end a unit where a symbol's hash meets a condition. Then a new spec changes or splits one unit. This depends on the present program only, so warm == clean holds. Cost: uneven units. Remembering the old count would break warm == clean.

## 4. Gone or off by default

- Op-counter names (`_tail_<name>_<opId>`, G-44): local functions are numbered per enclosing function.
- First-drainer ownership of closures (G-43): each unit has its own copy; two different bodies under one name crash.
- Type ids by first use (G-45): descriptors have names from the type.
- gc-leaf as a union over callers (G-46): now a function of the symbol (`GM/Context.elm:1097`).
- Shared string and type tables (G-48): each fragment has its own. Inside a unit a changed spec still shifts indices, which CG-16 covers.
- SpecId in symbols (F-35) and run-wide closure numbers in output (F-36): replaced by StableNames.
- Off in dev mode: `$sret`, `$psplit`, bytes fusion, constant hoisting, lambda sets. `psplit_lost2` in dev mode generates only Z (PROVED). Constant copying and CG-10 are still there (PROVED).
- A `String` constant is not copied: changing one redoes only its own unit (PROVED `string_inline`).

## 5. Old catalogue rows

| old | state | old | state |
|---|---|---|---|
| G-30 | still there, CG-23; slice wider than need, CG-13/14 | G-40 | still there, CG-4 |
| G-31 | changed: type hash instead of SpecId, CG-1 | G-41 | still there, CG-22; slice CG-21 |
| G-32 | still there, CG-12, CG-23 | G-42 | still there, CG-31 |
| G-33 | still there, CG-12, CG-23 | G-43 | gone |
| G-34 | still there, CG-9 | G-44 | gone |
| G-35 | still there, CG-4 | G-45 | gone; pool sharing remains, CG-20 |
| G-36 | still there, CG-5; now always the greatest fixpoint | G-46 | gone as a union; the ABI conflict crash remains, CG-30 |
| G-37 | still there, CG-4 | G-47 | still there, CG-10 to CG-13 |
| G-38 | still there, CG-4, CG-6; now a least fixpoint without a round limit | G-48 | gone between units |
| G-39 | still there, CG-6, CG-7 | | |

Neighbours: G-8 changed (CG-3). G-20 changed: the number is a stable member hash, and I did not see it in the output. G-28 is on again for constant data (CG-18). N9 is CG-19, N10 is CG-15, N11 is CG-28, N12 is CG-30. G-9, G-10, G-19, G-26, G-27 and F-37 belong to the `opt` and `mono` tracks; I did not check them.
B-14, B-15, B-20, B-21, B-23 and B-24 belong to the `backend` track.

## 6. Coverage

- **In full:** `Slices`, `Units`, `Backend`, `SpecFacts`, `StructReturn`, `ParamSplit`, `ConstThunks`, `HashedSpine`, `Context`, `Lambdas`, `Layouts`, `LogicalTypes`, `Bundle`, `StableNames`.
- **In part:** `TypeTable` (nearly all), `Functions` (to about line 1110, and kernel declarations), `Expr` (all places that read a table; not every lowering), `Store` (to the file functions), `StoreSweep` and `UnitRecord` (first half), `KernelAbi` (docs), `Patterns`, `TailRec`, `Ops`, `BytesFusion/Reify` (searches for table reads), `MO/ListTemplate`, `MO/CafHoist`, `MO/InlineSimplify`, `MO/AbiCloning` (the parts that name or copy).
- **Not read:** `Intrinsics`, `Types`, `Names`, `NamesDump`, `CtorCensus`, `BytesFusion/Emit`, `BytesFusion/LoopIR`, the five span modules (searched for table reads only), and the bytecode writer in the package `the-sett/elm-mlir` 6.0.0 (only its module text). That value names do not reach the bytes is PROVED by `local_rename`.
- `Store` and `StoreSweep` add no relation between units that I found: keys are content hashes, and a removed file only means the unit is generated again.

## 7. Unsure

- CG-8: the `$hashed` template comes from the first asker in SpecId order, and its call facts go into the slice unchanged. If two askers differ there, the slice could depend on SpecId order. SUSPECTED, not tested.
- CG-5, CG-7, CG-22, CG-25, CG-28 and CG-29 were read, not built.
- A case for a callback's member set (`member_added`) did not show CG-1, because the set was already open there. That the hash contains member tokens is READ, and nl-e6 shows two functions of `Prune` renamed that way.
- `out/names.txt` compares functions inside one fragment only, so for edits that move specs between buckets its "no type hash" column is too high. For x12-e4 use `out/x12b.txt`.
- The 21 edits were chosen to stress the compiler. The percentages are not a forecast for ordinary edits.
