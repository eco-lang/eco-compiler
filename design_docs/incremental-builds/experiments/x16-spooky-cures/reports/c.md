# Track c: function values and numbers made during monomorphization

Words used here.

- **Spec**: one function compiled for one type. `List.map` for Int and `List.map` for String are two specs.
- **Unit**: the generated code of one module. If a unit's text is the same after an edit, its machine code is reused.
- **Set**: for each arrow in a type the compiler notes which functions can be there, for example `Int -{B.f, C.g}-> Int`. `⊤` means "any function, I do not know which". This is called lambda-set specialization (LSS).
- **Name of a spec**: `C_g_$_12345`. The number is a hash of the spec's type, *sets included*. So a name in a set gets into the names of other functions.
- What sets are for: when a set has exactly **one** member, the call becomes a direct call. Sets of two or more have one small use: all members may agree on how many arguments they take at once (`_stage_hint`).

How things were checked. "Cases" are small programs, built before and after an edit (`h.py`). "Test programs" are the 764 programs of `e2e.py`; 18 of them fail their CHECK lines with the unchanged compiler too. "Case programs" are 330 programs of tracks c and x15, before and after their edits, compiled, run, and compared with the unchanged compiler's results (`c/runcases.py`; 323 of them print results). "Self-compile" is the compiler's own code (66,796 functions, 142.29 MB of text). In every case that ran, a warm build gave the same bytes as a clean one.

| row | cure in one line | tried? result | what it costs | remaining spookiness |
|---|---|---|---|---|
| R19 | keep names only for sets of one function (`maxSetSize` 0 -> 1); number lambdas by place | yes: `sigord`, `resultlam`, `laminsert` gone; tests same | code 0.5 % smaller; 134 of 1,148 argument-count hints lost | a set of one still has the holder's name and `let` path (`rename`, `letwrap`): R34, R35, R43 |
| R40 | do not fill constructor rows from other rows; give each constructor spec its type without sets | yes: only the edited module is generated; tests same | none found; code 0.3 % smaller, 38 functions differ, those read got a direct call. (Only removing the passes: 0 of 66,796 functions change, 6 added) | none seen |
| R41 | gone with R40; else use the full name as key | yes: `varctor6`, `contam` gone; tests same | none | none seen (R40 stays if only this is taken) |
| R76 | a demand for `g` says "this is `g`", not "one of the list" | yes: all four cases gone; tests same (the cap of R19 cures them too) | none found; code 0.3 % smaller, a few more direct calls | sets deeper in the type, if the cap is refused |
| R51 | own id (-1) for "any boxed" | yes: port programs with an unused `number` function 9 of 24 -> 24 of 24 | none; compiler's code identical | none seen |
| R57 | count `_dbgN` from 0 in each definition | yes: no unit is generated any more | none | none seen |

## R19. A new lambda in one module renames code in others

**Example.** `C.mkAdd` gives back one of two lambdas. `B` calls it. `G` is no relation of `C`.

```elm
-- C, before                      -- C, after: one unrelated lambda is put in front
mkAdd n =                         mkAdd n =
    if n > 3 then \x -> x + n         if List.length (List.filter (\k -> k > 2) [ n, 5 ]) > 1 then \x -> x + n
    else \x -> x - n                  else \x -> x - n
```

**Why it happens.** A lambda has no name, so the compiler makes one: holder, path of `let`s, and a number: "lambda 0 of `C.mkAdd`". The edit makes the old lambda 0 lambda 1. The names travel in the sets: the result of `mkAdd` is `Int -{C.mkAdd:0, C.mkAdd:1}-> Int`. `B` passes that value to `G.each`, so the spec of `G.each` has these names in its type, in its hash and in its symbol. `B` calls that symbol, so `B` changes too. Its code does the same as before.

**The needed part and the naming part.**
- Needed: *is there exactly one function that can arrive, and which one?* If so, the call is direct. `MonoOpt/AbiCloning.elm:1738, 2024, 2125` match `LSet [ m ]` and nothing longer. (READ)
- Naming only: the members of a set of two or more. No code is made from *who* they are. One small use is left: do they all take the same number of arguments (`MemberArity.setArity`, `MemberArity.elm:395`)? (READ)

**The spooky question.** "Which lambdas can arrive here, and which number does each one have in its holder?" The second half is asked of code that the receiver does not see.

**Cure.** Two parts.
1. **Do not keep the names of sets of two or more.** Set `lss.maxSetSize` from 0 (no limit) to 1 (`Config.elm:679`). The option exists. A larger set then reads as ⊤ (`Store.elm:2843, 2881`; `LssInfer.elm:1410, 1669`). One line.
2. **For the single-member sets that stay: number a lambda by its place, not by a count over the holder.** `IR/Typed/FreeLocals.elm:174-227` now counts per called function and argument position ("the first lambda that is argument 1 of `List.map`"). A new lambda somewhere else no longer renumbers. This overlaps with R35/R43 of other tracks: take one scheme, not two.

**Tried?** (MEASURED)
- Part 1, by configuration, unchanged compiler: `sigord` generated B, C, G and List; now only C and List (C really has new List code). `resultlam`: B and P become B alone. `list1r`, `listswap`: see R76.
- Parts 1 and 2 (in `c-all`): `laminsert` generated B and G; now only B.
- Not cured: `rename` (a private function `B.go` is renamed), `letwrap` (one more `let` around a call), `letname` and `caprename`. A single-member set still carries the holder's name and the `let` path. That is R34/R35/R43.
- `c-all`: 764 test programs, same 18 CHECK failures, no output differs. 330 case programs: no result differs.
- Part 2 alone was not built; it is measured only inside `c-all`. `mutie` and `mutie2` in `c-all`: only C and, for `mutie`, the List copy that names C's function.

**Cost.** Self-compile with part 1 alone (MEASURED): functions 66,796 -> 66,455, text 142.29 -> 141.52 MB. So code gets smaller: 341 copies existed only because their sets had different names. Of the 66,455 functions, 66,353 are equal to an old one up to hashes; 102 differ. I read a sample of these by kind:
- 34 lose only the argument-count hint. In total `_stage_hint` goes from 1,148 to 1,014 calls.
- About 30 get *better*: a call that was through a pointer is now direct. The examples I read are the same ones that R76's own patch improves: the neighbours' names were what hid the single function. Direct calls go from 30,067 to 30,092.
- No function of the source has more calls through a pointer than before, and none that has the same number of copies has fewer direct calls (`c/lost.py`).

Speed was not measured. Borrow inference (off by default) also reads larger sets and would see less.

**Risk.** ⊤ is always a correct answer, so part 1 is sound. "One or more than one" is still a fact about what arrives, so adding a *second* function can turn a direct call into an indirect one. That is needed, and it comes along calls only. Part 2 is sound if two lambdas never get one name; the count per place keeps them apart (READ). The build option for the cap changes the key of stored state, so old state is not mixed in (`Config.elm:1982`, READ).

**Alternatives.**
- *Keep the hint: ⊤ that carries a common argument count.* Would save the 134 hints. New kind of annotation in every consumer. Not worth it before a measurement says so.
- *Hash the set by contents of the lambdas.* No: then a changed body renames the receivers. It moves the effect.
- *Read facts per arrow, not the whole signature (MO-22); read only kind, arity and alias of a target (MO-24).* This reduces translation work, not generated code. Good second step, not built.

## R40. Storing a lambda in a constructor touches everyone who uses it

**Example.**

```elm
module K exposing (..)
type Box = Wrap (Int -> Int)

-- B:  b n xs = count [ Wrap ] n :: xs                 stores Wrap itself as a value
-- C:  mk n = Wrap (\y -> y - n)                       rename mk: B is generated again
```

**Why it happens.** The constructor function `K.Wrap` is a spec like any other. In `C` its type says "holds C's lambda". In `B` nobody knows what it holds. After all functions are translated, two **settle** passes go over every row of `Wrap` in the program and copy what one row knows into the rows that do not know (`Monomorphize.elm:1884 settleCtorRows`, `:1972 settleVarCtorRows`; order in `:1160 settlePasses`). Then specs with equal types are merged (`:1411`). So `B`'s row gets the name of `C`'s lambda, and `B` calls a symbol that contains it. The aim, as I read it, is to find direct calls behind a constructor.

**The spooky question.** "What does *anyone* in the program store in this constructor?"

**Cure.** Do not ask. Replace both passes by one that needs no other row: `widenCtorRows` gives each constructor spec its own type with all sets ⊤ (`c-r40b`, 41 changed lines, all in `Monomorphize.elm`). A constructor's code only stores its arguments; it never calls them. So it is the same code whatever the functions are, and one spec per memory layout is enough. The types of the *values* that hold a `Box` keep their sets.

**Tried?** (MEASURED) Two forms.
- `c-r40` only removes the two passes. This repeats X7c on today's compiler: **all 66,796 functions are equal up to hashes; 6 are added** (copies of `Compiler_Lexer_Primitives_Eerr`, which no longer merge). `merge1`-`merge5`, `ctorrows`, `ctorrowsnone`, `ctortop`: B is no longer generated without an import path. But K still is, because K's symbol for `Wrap` still names C's lambda.
- `c-r40b`: `merge1`, `merge2`, `merge3`, `merge5`, `ctorrows`, `ctorrowsnone`, `ctortop`: **only the edited module** is generated. `merge4` also generates K, rightly: the edit stops using `K.Nope`. `varctor4`: `elm/core:Maybe` is no longer renamed for a lambda in a `Just`.
- A new case, `ambctor` (`c/amb.py`): B passes `K.Wrap` to `Maybe.map`; C, which B does not know, *begins* to build `K.Wrap`. Unchanged compiler: B is generated again with no import path. In `c-all`: B is not touched.
- Test programs: `c-r40` and `c-r40b` both 18 CHECK failures as before, no output differs. Generated text differs in 214 of 764 programs for `c-r40b`, but **no function has a body that was not there before**; 5 functions fewer. Case programs: no result differs.
- Self-compile of `c-r40b`: functions 66,796 -> 65,782, text 142.29 -> 141.80 MB. 65,744 functions are equal to an old one up to hashes; 38 differ. The ones I looked at (`Maybe.map`, `Dups.detectHelp` and others) now call a constructor directly. Direct calls 30,067 -> 30,115. No source function has more calls through a pointer.

**Cost.** Code: none found; it gets smaller (MEASURED). The passes themselves go away, so a little less work (ESTIMATE). Lost: the chance that a future optimisation reads "what is in this constructor" from the constructor's own type.

**Risk.** MONO_017 says a constructor's registered type is "the function type the constructor was requested at" and that "lambda-set analysis reads constructor payload sets from those parameters". The text must be changed. The reader is borrow inference (`MonoOpt/Borrow/LssFacts.elm`), which is off by default; I did not run it with the cure. ⊤ there means "unknown", the safe side.

**Alternatives.** *Settle only inside one module*: still needs a whole-module question and still puts names in K's symbols; gains nothing, as no code uses it. *Keep the passes but hash without them*: two specs with one symbol but different types; breaks MONO_017 and hides a dependency.

## R41. Two unrelated types with the same constructor name

**Example.** `B` has `type Box = Wrap (Int -> Int)`. `C` has its own, unrelated `type Bag = Wrap (Int -> Int)`. Rename a function in `C`: `B` is generated again.

**Why it happens.** The settle pass of R40 keeps its notes under the text `Wrap|<position>`, without the module (`Monomorphize.elm:1972`; `SettleInputs.elm:286-291`, where the module is thrown away as `_`). It is an oversight: the sister pass at `:1884` uses the full name.

**The spooky question.** "What does anyone store in *any* constructor called `Wrap`?"

**Cure.** R40's cure removes the notes, and R41 with them. If R40 is not taken: use package, module and name as the key (`ctorCellKey`, `c-r41`, 26 lines; also in the self-check `LoopCheck.elm:1085`).

**Tried?** (MEASURED) `c-r41`: `varctor6` generated B and C, now only C. `varctor7` and `contam`: B is no longer touched; the edited module, one pool of type descriptions, and `elm/core:List` with identical text remain. Test programs: 0 of 764 differ in text. `merge1` (one shared constructor) stays spooky, as expected: that is R40. `c-r40` and `c-r40b` also cure `varctor6` and `contam`.

**Cost.** None seen. I did not run a self-compile with `c-r41` alone.

**Risk.** Very low. The old key could only mix in *wrong* information, about a type that has nothing to do with the row. I found no case where that gave wrong code, because nothing reads it for code.

## R76. Neighbours in a list of functions

**Example.** `A` has `fns = [ B.f, C.f, D.f ]`. Rename `B.f`, or change the order. C and D are generated again.

**Why it happens.** All elements of a list have one type, so each element's type is `Int -{B.f, C.f, D.f}-> Int`: the set says what the *list* holds. The compiler then asks for "`C.f` at this type". The step that should write "this is C.f" on the arrow (`Translate.elm:4469 stampSpineGo`) sees a set already there and leaves it (`:4495`, counted as `alreadySet`). So the names of the neighbours get into the key and symbol of `C.f`.

**The spooky question.** "Who else stands beside me where I am mentioned?"

**Cure.** In a *demand* for `g`, if the set on `g`'s own arrow contains `g`, keep only `g` (`c-r76`, 30 lines: `stampDemandSpine`, used by `enqueueSpecStamped` at `:4511` and in the short cut for calls at `:2804`). The list itself keeps its full set. If `g` is not in the set, it is left alone.

**The function that passes itself on.** `C.g n = C.app C.g (n - 1)` mentions itself. Its inner mention gets the type of its own arrow. Today that arrow holds the neighbours, so their names go on into `C.app` (case `self`: renaming `B.f` gave new names to `C.f` twice, `C.g` *and* `C.app`). With the cure the arrow says `{C.g}` from the start, and the inner mention asks for the same spec.

**Tried?** The cap of R19 cures the same cases by another road (MEASURED, unchanged compiler with `maxSetSize` 1, and again in `c-all`): `list1r` generates A and B (was A to E), `listswap` only A (was A to E), `self` A and B, `selfswap` only A, `resneigh` A and B. A set of three becomes ⊤, and ⊤ is replaced by "this is C.f".
The patch itself, `c-r76`, without the cap (MEASURED): `list1r` generates A and B, `listswap` only A, `self` A and B, `selfswap` only A, `resneigh` A and B, `selfcase` A and B. C, D, E and `C.app` keep their names. Test programs: 18 CHECK failures as before, no output differs; text differs in 15 programs, no function has a new body, 6 functions fewer, 2 indirect calls fewer. Case programs: no result differs.
- Self-compile of `c-r76`: functions 66,796 -> 66,647, text 142.29 -> 141.90 MB; 66,579 equal to an old one up to hashes, 68 differ. In most of these a call through a pointer became direct (for example in `List.foldl`). Direct calls 30,067 -> 30,109. One function, `MonoKeys.kthen`, has one copy more (3 -> 4).

**Which one to take.** With the cap, R76 is not needed for these cases, and `c-all` does not contain it. It is still the more honest rule, because it does not depend on the cap. Take it if the cap is refused.

**Cost.** None found (MEASURED, self-compile above).

**Risk.** A value demanded as `g` *is* `g`, so `{g}` on its own arrow is true. LSS_013 says the same for values. LSS_010 (the registry type is the join of all demands) holds, as the narrowed type is what is demanded. What is left: sets deeper in the type (what `g` *returns* or *takes*) are not narrowed, so without the cap `resneigh`-like cases with known sets could still see a neighbour.

## R51. The wrong-code bug: variable 0 has two meanings

**Example.** Put this unused function first in a program with ports. It must sort before everything else.

```elm
aa : number -> number
aa x = x
```

The program then crashes, or does not compile.

**Why it happens.** Each type variable has a number, from 0 up (`PreMono/AssignMVarIds.elm:261`). To make one key for "any boxed value", the compiler writes every boxed variable as variable `firstMVarId`, which is also 0 (`IR/Mono.elm:4233 specKeyType`, `:881 normKey`, `:3744`). So the first variable of the program and the stand-in are the same. If the first one is a `number`, later steps that look up variable 0 get "number" for things that are boxed.

**The spooky question.** "Which type variable is the first of the whole program?"

**Cure.** Give the stand-in its own id that is never handed out: `TypeIds.boxedMVarId`, value -1 (`c-r51`, 49 lines). Every use that means "any boxed" changes to it:
- `IR/Mono.elm`: `normKey`, `specKeyTypeChanged`, the leaf type for ports at `:3744`;
- `GenerateMlir/UnitRecord.elm:378-381` and `GenerateMlir/Expr.elm:1963`;
- the state file: `SpecCodec.elm:1645` and its row for "variable 0"; `SpecState.entryOf` no longer looks at the class of variable 0. The format number goes from 2 to 3, so old files are refused.

Left as they are, after reading: the start of the supply at 0; `Subst/Monomorphize.elm:578` (the other engine, an empty table); a local renumbering for a comparison in `Solver/Monomorphize.elm:1777`.

**Tried?** (MEASURED) 24 port programs, linked with the small C host from `/tmp/rel/bug`:

| | as they are | with the unused `aa` |
|---|---|---|
| unchanged compiler | 24 of 24 pass | **9 of 24 pass** (14 crash, 1 does not compile) |
| `c-r51` | 24 of 24 | **24 of 24** |
| `c-all` | 24 of 24 | 24 of 24 |

- The 9 that pass before are the `PortEncoding*` programs, which only print at the start. All 15 programs that take part in a port exchange fail.
- Cases `first_num`, `var0`, `var0b`, `var0far`, `var0far2`: with the cure the output does not change at all. Before, `first_num` generated A, B, `elm/core:Maybe` and a new type pool. Only `number` triggers it; `comparable`, `appendable` and `compappend` do not.
- Test programs: 0 of 764 differ in text. Self-compile: all 66,796 functions identical, byte for byte.
- 64 ordinary test programs (one in twelve) with `aa` added pass with *both* compilers. So the bug needs a port or something like it, and the ordinary suite cannot find it. **Add a port test with `aa`.**

**Cost.** None. **Risk.** Low. Something could take a negative id as an array index; the runs above did not show it, and I read the uses of `firstMVarId`, not every use of an id.

**Alternative.** *Start the supply at 1 and keep 0 for the stand-in.* Works too, but then every place that assumes "first = 0" must be found. With -1 a forgotten place shows as a clear mismatch.

## R57. One counter for `Debug.toString` used as a value

**Example.** Module `Aa` gets an unused `List.map Debug.toString xs`. Module `Zz` already has one. Later a comment is added in `Zz`: `Zz` is translated and generated again (with the same text in this case).

**Why it happens.** `Debug.toString` used as a value becomes a lambda `\_dbg7 -> Debug.toString _dbg7`. The 7 comes from one counter that runs through the whole program in name order (`PreMono/TypedDebugValues.elm:119-121`, use at `:516`). The local name is part of the hash of the definition's body.

**The spooky question.** "How many `Debug` values are in all definitions that sort before me?"

**Cure.** Start at 0 in each definition: in `run` for each node, and in `rewriteNode` for each member of a group of mutually recursive definitions (`c-r57`, 8 lines).

**Tried?** (MEASURED) `dbg_both`, `dbg_zz` and `dbg_debug`: no unit is generated and the output equals the base. Before, `dbg_both` translated and generated `Zz`. Test programs: 0 of 764 differ in text. Case programs: no result differs. The compiler has no `Debug` values, so a self-compile says nothing here.

**Cost.** None. **Risk.** Two definitions can now both have a local `_dbg0`. If one is copied into the other, the names could meet. The same is true for names that users choose, such as `x`, so the copying steps must handle it already. `_kvN` and `_eta<n>` restart per definition too (READ).

## All cures together (`c-all`)

R51 + R57 + R40b + R19 parts 1 and 2. Not in it: `c-r41` (covered by R40b) and `c-r76` (covered by the cap). The two were not run together with it.

- Cases (MEASURED): all of the above at once, warm equals clean in every case. Spooky effects that are left: `rename`, `letwrap` (names of single functions).
- Test programs: 18 CHECK failures as before, no output differs. In 296 programs the text differs; in 11 of them there are 20 functions with a body that was not seen before. There are 26 fewer hints and 2 fewer calls through `papExtend`. Functions 8,724 -> 8,712.
- Case programs: 330, no result differs. Port programs: 24 of 24, also with `aa`.
- Self-compile (MEASURED): functions 66,796 -> 65,459 (2.0 % fewer), text 142.29 -> 141.04 MB (0.9 % less). 65,319 functions are equal to an old one up to hashes; 140 differ. Constructors give most of the saving: 277 fewer copies of the two parser error constructors `Eerr` and `Cerr`, 62 fewer of `Maybe.Just`.
- Calls: direct through a known function 30,067 -> 30,140; through a pointer 12,538 -> 12,367; argument-count hints 1,148 -> 972. No source function has more calls through a pointer than before, and none with the same number of copies has fewer direct calls.
- Against R19 part 1 alone, 40 more functions differ, for example `Maybe.map`. Nearly all of them now call a constructor directly. The reason is `AbiCloning.elm:3670 matchSpec` (OP-12 of the earlier report): it makes a direct call only if *exactly one* spec in the whole program fits. With one spec per layout this is always so for constructors.

## Not checked

- Speed, for any cure.
- Borrow inference and development mode. In development mode sets are off, so R19, R40, R41 and R76 do not exist there (READ).
- The unit tests of the compiler (`elm-tests`) and the full E2E target were not run. `LoopCheck` (the self-check) was changed in `c-r41` but not switched on.
- The invariant texts (MONO_017, and those that describe the settle passes) were not edited.
- `matchSpec` asks "is there exactly one spec that fits, in the whole program?" also for ordinary functions. That is not in my rows. R40b takes it away for constructors only.
- Part 2 of R19 was never tried without the other cures.

Patches: `/tmp/fix/v/c-*/changes.patch`. Extra cases: `/tmp/fix/c/more.py`. Port check: `/tmp/fix/c/ports.py`.

