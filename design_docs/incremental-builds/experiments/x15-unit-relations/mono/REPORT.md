# Track `mono`: relations of monomorphization with lambda-set specialization

Paths are under `/work/compiler/src/Compiler/`. MM = `Monomorphize/Solver/Monomorphize.elm`, ENG = `.../Engine.elm`,
TR = `.../Translate.elm`, SI = `.../SettleInputs.elm`, SS = `.../SpecState.elm`, DF = `.../DefFacts.elm`.
Cases: `/tmp/rel/mono/cases.py`, results in `/tmp/rel/mono/out/runs/`. "PROVED (case)" = I built base, warm and clean.
In every case of `cases.py` the warm output was equal to the clean output.
Unless a row says otherwise it is about optimized mode. **In development mode lambda sets are off** (`Config.elm:1054` ff.).

## 1. Most important findings

1. **Bug, and the strangest relation: the class of type variable number 0.** An unused `aa : number -> number` added to the
   first module by name refuses the whole state file (every spec translated again) and gives **wrong code**: a `String` port
   payload is unboxed as an `Int` (MO-01). The cure looks like one line.
2. **The name of an instance contains its requester.** `List.foldr` called from `B.go` is named after `B.go`, the lambda's `let`
   path and ordinal, the type of `B.go`, and the names of captured locals. Rename `go`, wrap the call in a `let`, or add a
   parameter to it: the instance in `elm/core:List` is renamed and that unit is generated again (MO-02 to MO-06).
3. The change travels on: a lambda inserted in `C.mkAdd` dirties `G`, which has no import path to `C` (MO-07).
4. **Modules with nothing in common except a constructor name are coupled.** Constructor cells are keyed by the bare name
   (MO-10). Renaming a function in `C` changed the bytes of unrelated `B`. Cure: put the module in the key.
5. Users of one constructor are coupled through its settled rows (MO-11).
6. Two unrelated users of one generic function share its **output unit**, but one does not dirty the other's own unit (MO-08).
7. Three of the five parts of the member name can be made stable cheaply. The holder's name cannot; only placing instances with
   the requester removes it (section 3.2).

## 2. Relations

M/S/U/B as in the brief. E = essential, O = optimisation, R = representation, A = artificial.

| id | relation (X <= Y) | path | trigger edit -> what is redone | kind | stabiliser and its cost | mark, file:line | old id |
|---|---|---|---|---|---|---|---|
| MO-01 | every spec, and code of any spec with an unfixed type variable <= class of type variable 0, the first variable of the first annotation in global order | nothing but same program | unused `number` function in the first module -> S for **all** specs (`taken=0`), U where a boxed variable is closed to `Int`; wrong code | A (bug) | give the canonical boxed variable an id outside the supply; no cost seen; format bump of the state file | PROVED (`var0`, `var0far`, `var0far2`; controls `var0b`, `var0c`). `IR/Mono.elm:4233` `specKeyType`, `Prune.elm:271`, SS:531, `PreMono/AssignMVarIds.elm:261` | new; residue of F-12, F-30 |
| MO-02 | key and symbol of a callee's instance <= **name and module of the function that holds the lambda passed** | against import order; any distance | rename private `B.go` -> S of `B.b`, `B.gone` and all instances that get its lambdas; U of `B`, `G`, `elm/core:List` | A | not by naming alone; owner = requester (3.2) | rename PROVED (`rename`), move READ. `IR/Typed/FreeLocals.elm:100-240`, `Solver/MemberNames.elm:313`, `IR/Mono/StableNames.elm:456` | F-19, F-34 |
| MO-03 | same <= **ordinal of the lambda** in its holder | as MO-02 | insert an earlier lambda in the same function -> S+U of the callees of later lambdas | A | name by callee and argument position; cheap; still a function of the source | PROVED (`laminsert`; `deflambda`: another function does not matter) | F-34 |
| MO-04 | same <= **let path** | as MO-02 | wrap the call in a `let`, or rename the `let` -> as MO-02 | A | leave out `let`s that hold no function; a renamed local function stays | PROVED (`letwrap`, `letname`) | F-34 |
| MO-05 | same <= **widened type of the enclosing spec** (qualifier) | as MO-02 | add an unused parameter to `B.go`, or swap two -> as MO-02 | A for a definition without type variables, else E | qualify only by the instantiation of the type variables; section 3.2 | PROVED (`qual`, `retype`). ENG:1466, ENG:1927 | F-34 |
| MO-06 | same <= **names of captured locals** that hold functions | as MO-02 | rename parameter `fun` to `fan` -> S+U in `G`, `elm/core:List` | A | write the index of the capture, not its name; cheap | PROVED (`caprename`). ENG:1673 | F-34 |
| MO-07 | callers of X, and instances they ask for <= X's signature, which lists its lambdas by MO-02 names | through n others, then against import order | insert a lambda in `C.mkAdd` -> S of `B.b`, U of `B`, and of `G` with **no import path** | E (which functions come back), A (how they are named) | as MO-03 | PROVED (`sigord`; `sigbody`: a body change alone does not travel). `Solver/ReadSet.elm:303` | F-21 |
| MO-08 | output unit of a generic function's module <= the set of instances asked for anywhere | against import order; package units too | `C` asks for `S.size` at `Float` -> U of `S`, `elm/core:List`; `B`, the other user, untouched | A at the level of units, E for the instance | instances in the requester's unit, or smaller units | PROVED (`nolam`; `nolam2`: no effect while another user remains) | F-18, F-19 |
| MO-09 | an instance exists <= some finished node refers to it from `main` | against import order | remove the last use -> instance and its slice go, U of its home | E | none | PROVED (`ctorrowsnone`). ENG:3716, MM:1547 | F-18, F-41 |
| MO-10 | settled type and symbol of a constructor's spec, and its users' bytes <= rows of **any constructor of the same bare name** | nothing but the name | `C` renames a function whose lambda is in its own `Wrap` -> U of `B`, which stores its own `Wrap` as a value. `D` renames its `Wrap` -> `B`'s cell is no longer spoiled, U of `B` | A | key by qualified constructor; MM:1972 and SI:286 are the two places; makes some sets smaller, so output changes once | PROVED (`varctor6`, `varctor7`, `contam`) | F-27, N2 |
| MO-11 | settled rows of constructor K.C <= every other row of K.C | share a constructor; no import path | `C` renames or adds a lambda in `K.Wrap` -> U of `K` and of `B` | O | leave rows at ⊤ that span owners: 0 of 57,105 functions differed (X7c, 2026-12-06, not repeated) | PROVED (`merge1` to `merge5`; `ctortop`: `B` generated, bytes identical). MM:1884, MM:1972 | F-26, F-27 |
| MO-12 | a cell is not filled <= a caller applied that constructor to an unresolved function (`flexCtorSpecs`) | share a constructor name | first or last such call -> as MO-10 | O | with MO-10; a count per constructor is enough | READ TR:2908, ENG:2212, SI:292 | N1 |
| MO-13 | variable sets in rows <= bodies of all closures of the members named | share a member | a body whose result type gets another function -> rows, symbols, U | O | as MO-11 | READ MM:2155, SI:70 | F-28 |
| MO-14 | row of X <= declared arity of members' globals | share a member | arity of a partially applied function changes | E | none needed | READ MM:2351, MM:2434 | F-29 |
| MO-15 | references in X <= which specs of a global **end equal** | share a callee | a class appears or splits -> references change | O | none cheap; keep all specs costs code | merging PROVED (`mutie`: `mergedSpecs=1`), effect on bytes READ. MM:1410 | F-25 part |
| MO-16 | body that stands for the class <= the requesters' names (least filing key) | share a callee | requester with a smaller name comes or goes | A | choose by content of the body | READ MM:1589. Not seen in 13 edits (`mutie`, `mergeflip_*`, `mergeleave*`) | F-25, N4 |
| MO-17 | the same, on equal keys <= SpecId | nothing | none seen (`mergeTies=0`) | A | as MO-16 | READ MM:1589 | N4 |
| MO-18 | member blocked for ABI cloning <= a caller's demand carries an open recursion (`muTied`) | share a member | recursion through a continuation starts or ends -> direct calls of that member | O | record it in the contribution of the spec that wrote it | READ ENG:2050, MM:5984, `MonoOpt/AbiCloning.elm:896` | F-31, N1 |
| MO-19 | mint key of a lambda <= least stable token in the demand | against import order | the demand gets another member | A | already by content; tie counted (`tieEqual=0`) | READ MM:5451 | F-31, F-32 |
| MO-20 | X's translation <= **annotation** of a global named | direct | callee's type changes | E | none | READ `IR/Typed/BodyHash.elm` | F-20 |
| MO-21 | X's translation <= declared arity, node kind, kernel alias of a global named | direct | callee gains a parameter | E | none | READ ReadSet:230, LssInfer:2665 | F-22 |
| MO-22 | X's translation <= the **whole** signature of a callee, also arrows X does not use | direct | any arrow changes -> S | E, coarse | hash per arrow; more facts per record | READ ReadSet:303 | F-21 |
| MO-23 | X's translation <= the **whole declaration** of a type it matches | share a type | rename a type variable of `T` -> S of 6 specs in 3 modules, no U; add a constructor -> S of `B.f`, U of `A`, `B` with identical bytes | E, coarse | number the variables instead of naming them; cheap | PROVED (`tyvar`, `addctor`). ReadSet:391 | F-39 |
| MO-24 | target facts <= annotation, interface **and** signature of the single member called | share a member | a signature change of the target -> S | E, coarse | hash only what `devirtGlobalTarget` reads: kind, arity, alias | READ TR:2149, ReadSet | part of F-21 |
| MO-25 | spec's own type <= join of body and demand; own members on its spine | self | - | E | - | READ MM:5202-5412, TR:4440 | F-23, F-25 |
| MO-26 | a spec of a recursive group <= its siblings | same module | edit one member -> S of all | E | none | READ | F-38 |
| MO-27 | all definitions' facts <= header: **all kernel aliases** and the entry module | nothing but same program | add a package that has a kernel alias, unused -> facts of 26 of 26 modules computed again; no S, no U | A | fact per kernel (`karity k` exists) | PROVED (by hand: `cases/pkgadd` with `elm/parser`; control `cases/pkgadd2`). DF:308 | N6 |
| MO-28 | facts of a package module <= artefacts of **all** packages together | same program | add a package without kernels, unused -> facts of all 21 package modules computed again, not of the 4 project modules; no S | A | hash per package | PROVED (`cases/pkgadd2`, by hand, `elm-community/maybe-extra`). DF:18-21 | new |
| MO-29 | facts of module X <= interfaces and signatures of all foreign globals it names, one joint hash | direct | one changes -> all of X's definitions computed again | A, coarse | hash per definition | READ DF:20-24 | F-16, F-21 |
| MO-30 | crash or not <= all aliases of one kernel agree on arity | nothing | packages only | A | check per package | READ LssInfer:2877 | N6 |
| MO-31 | a record's section <= filing keys of specs it names in other sections | direct | key changes -> section written again; no S | R | none needed | READ SS:40-52, SS:1191 | - |
| MO-32 | whole state file <= entry module, cache version, compiler, configuration; and no duplicate key | same program | other entry -> all S | E / A | - | READ SS:531, SS:641 | - |
| MO-33 | build fails <= specs per global > 50000, type size > 400000, polymorphic recursion | share a callee | errors only; warm failure falls back to cold | E | recursion check follows the *first* scheduler | READ ENG:2378, ENG:2423, MM:506 | N5 |
| MO-34 | build fails <= unknown member, member cycle, equal hashes, equal symbols | nothing | practically never | A | 52-bit hashes; crash is right | READ `MemberNames.elm:176`, StableNames:630 | N12 |
| MO-35 | port table <= specs of ports; first writer wins, sorted by key | same program | port added or removed | E | none | READ TR:1224, MM:5974 | N1 |
| MO-36 | constructor shapes <= custom types of live specs, ports, flags | share a type | first use of a type anywhere -> a new shape | E | none | READ Prune:267-333 | F-39, F-41 |
| MO-37 | constructor specs in **package** modules (`Maybe.Just`) <= lambda stored in them | against import order | as MO-02 -> U of `elm/core:Maybe` | A | constructors differ only in type: name them by widened type; loses exact targets behind a constructor | PROVED (`varctor4`) | F-19 |

## 3. Explanations

### 3.1 MO-01: type variable 0

`specKeyType` gives every boxed type variable of a filing key the id `firstMVarId`, 0. But 0 is also the first id that
`AssignMVarIds` hands out. If the variable that gets it is a `number`, `Prune` asks "is variable 0 a number?", hears yes, and
turns the boxed variables of filing types into `Int`. `SpecState.entryOf` knows of the clash and refuses the file; the code
generated is wrong nevertheless.

Smallest example (`var0run`): `port out : String -> Cmd msg`; add `aa : number -> number` to `A`, unused. `A.out` becomes

    %18 = "eco.unbox"(%arg7) : (!eco.value) -> i64
    %19 = "eco.call"(%17, %18) {callee = @Elm_Kernel_Platform_leaf_Int}

where `%arg7` is the String. The clean build does this too. I read this in the MLIR; the programs ran to the end in `eco-run`,
but no host read the port, so I did **not** observe a wrong value being received.

### 3.2 How far can a name be independent of its requester?

A member is written `<module>.<holder>#<let path>:<ordinal> | qualifier | instance | captures`. All of it is hashed into the
symbol of every instance that receives the lambda. Changing only the lambda's **body** renames nothing (`lamedit`, `sigbody`).

| idea | removes | cost |
|---|---|---|
| Captures by index | MO-06 | small |
| No qualifier when the enclosing definition has no type variables | MO-05 for those | small. All its specs have the same widened type, so the qualifier separates nothing. Argued, not tested |
| Ordinal per callee and argument position | most of MO-03 | small; two equal calls still need a number |
| Hash of the lambda's body as its name | MO-02 to MO-05 | **not advised**: the most common edit, to a body, would then rename the instance, which today it does not. Equal lambdas of two modules would share an instance that calls one owner's closure: a new coupling |
| Numbers kept from build to build | all | breaks warm == clean |
| Instance placed in the requester's unit | the effect of MO-02 to MO-08, MO-37 on other units | X2 (2026-10-06): copies 119.5 % of code, sharing at an import dominator 101.7 %; 86 % of instances have one requester. An edit of a generic body then dirties all requesters. Does not cure MO-10, MO-11 |

The first three keep warm == clean, since they are functions of the source. None was built.

### 3.3 MO-10: the bare constructor name

`B`: `type Box = Wrap (Int -> Int) | Nope`, with `Wrap` only stored as a value. Nothing in `B` says which functions it holds, so
its set is a variable. `C` has its own `type Box = Wrap ...` and applies it to a lambda in `C.mk`. The pass fills `B`'s variable
with `C`'s lambda, so `B_Wrap`'s name contains `C.mk`. The dump shows it: `B.Wrap ... in=author/project/C.mk#:1`.
In the cases I tried this needs a constructor used as a value and never applied; when `B` also applied it, `B`'s own ⊤ row
stopped the fill (`varctor`, `varctor8`). How often it happens in large programs I did not count.

### 3.4 Are two users of one generic function coupled?

- Output unit: yes (MO-08). Merge class: yes (MO-15). Settles: only through constructors or shared members (MO-10 to MO-13).
- The other user's own unit: no, in `nolam`, `nolam2`, `sharedspec`, `mutie`.

### 3.5 For other tracks

- Renaming a constructor in `C` generates `elm/core:List` again with **identical** bytes (`varctor5`, `ctorname`); the slice key
  covers constructor names the fragment does not contain. Same for `addctor` in `A` and `B`.
- `mergeBodiesDiffer` was 1 in the warm build of `mutie` and 0 in its base. Probably an artefact: installed records have no
  source positions. SUSPECTED. Do not use that counter from warm builds.

## 4. Gone or off by default

- Join of all callers' demands in one spec (F-24): off, `maxSpecsPerGlobal = 0`. With a budget the state file is off too.
- Set-size widening: off, `maxSetSize = 0`.
- Number taint from earlier items (F-30): gone; bindings end with the item. MO-01 is what is left of the idea.
- SpecIds, member ids, lambda counters, type-variable counters in emitted names (F-33, F-35, F-36, F-37): gone.
- All member relations (MO-02 to MO-07, MO-10 to MO-19, MO-37): absent in development mode, where lambda sets are off.
  PROVED for renaming and inserting (`devrename`, `devlaminsert`: only `B` generated).
- A spec's dependence on a callee's **body**: does not exist (`lamedit`, `sigbody`).
- Position, comment, name of a lambda's argument: no effect on other units (`comment`: `B` generated, bytes identical).

## 5. Old catalogue

| old | now |
|---|---|
| F-12 | ids still counted; reach a decision only in MO-01 |
| F-13, F-17 | internal ids only; not examined further here (front/main tracks) |
| F-14 | flags are a root (MM:304); not studied further |
| F-18, F-19 | there: MO-08, MO-09, MO-02 to MO-06 |
| F-20, F-21, F-22 | there: MO-20, MO-07/22, MO-21 |
| F-23, F-25 | there: MO-25, MO-15/16 |
| F-24 | off by default |
| F-26, F-27, F-28, F-29 | there: MO-11, MO-10, MO-13, MO-14 |
| F-30 | gone, except MO-01 |
| F-31, F-32 | changed: least stable token, MO-18, MO-19 |
| F-33, F-35, F-36, F-37 | gone from names; ids remain in memory |
| F-34 | there: MO-02 to MO-06 |
| F-38, F-39 | there: MO-26, MO-23/36 |
| F-40 | static table in the compiler; no relation between units |
| F-41 | there: MO-09, MO-36 |
| N1, N2, N4, N5, N6, N12, N13 | MO-12/18/35, MO-10, MO-16/17, MO-33, MO-27/30, MO-34, section 4 |
| N3, N7 to N11 | other tracks |

## 6. Coverage

- **In full:** StableNames, Registry, MemberNames, SettleInputs, Contribution, ReadSet, Prune, GlobalIds, ValidateLimits.
- **Most of it:** Engine (not the counters near 2060-2195, nor parts of 4110-4554), SpecState (to 1650 of 2195).
- **Parts:** Monomorphize driver (not 2615-4735, the report code), DefFacts, MonoKeys, FreeLocals, Translate (the places that
  enqueue, stamp, devirtualize, register ports; about 700 of 8054 lines), LssInfer (header, signatures of functions, 2655-2920),
  SpecCodec (header and rows), Analysis (shapes), PortTypes, BodyHash (header).
- **Header only:** RepresentationMeets, DynamicTypes, ValidateLayout, ResolveAccessorValues, Zonk, KernelSetFacts.
- **Not read:** Store (searched only), FlowCheck, LoopCheck, StaleCheck, Diff, KernelAbi, Shuffle, TypeSubst, the Subst engine.

## 7. Unsure

- Translate and LssInfer were not read line by line. A read there that is not logged would be a missed relation; I relied on
  searching for the Engine accessors.
- MO-12, MO-13, MO-16, MO-18 have no experiment that shows an effect on another unit.
- The cost figures are from older compilers (October and early December) and were not measured again.
- All cases are small programs. I have no frequencies for the compiler's own source.
