# Track `front`: from source files to the input of monomorphization

Paths are relative to `/work/compiler/src`. M = module compiled again, S = spec translated again, U = output unit generated again, B = back-end work.
PROVED = shown by a case of mine: `/tmp/rel/front/cases.py` (output `out/`), `cases2.py` (`out2/`, `out2.txt`, `out2b.txt`), `cases3.py` (`out3/`), `cases4.py` (`out4/`), `hand.py` and `alt.py` (`hand/`; edits of elm.json and of files). `defs.py` compares definitions files. "Case x" names one of them. PROVED* = shown by a sibling report (x14 `reports/passes.md`, `review-sound.md`, `trace.md`), not repeated by me.
In every case that compiles, warm output == clean output.

## 1. Most important findings

1. An import dependency is per name, not per module. A new unused export, type or private function recompiles nobody else. What crosses a module boundary is the text of the annotations and union declarations asked for.
2. That text says more than the type does. It has the names of type variables, the names of aliases and the full expansion of every alias. A rename of a type variable in an unexported helper recompiles importers and translates their specs again, with identical output (FE-3, FE-4). This is the largest artificial relation of the segment, and it travels through modules whose exports have no annotation.
3. A field added to a record alias recompiles every module whose own exports mention the record, at any distance, though none touches the field (FE-5). A closed custom type around the record stops M and S at the importers, but not U.
4. Facts pass through unedited middle modules without M: alias targets (any chain length), eta arity, lambda-set signatures (FE-12 to FE-14).
5. One run-wide counter still reaches a stored hash: `_dbgN` (FE-17), only when `Debug` functions are used as values. After such a warm build the definitions file differs from that of a clean build.
6. A definition that becomes recursive causes S for every definition that names it, by a hash of its node kind (FE-15).
7. `elm.json` is compared by bytes: one added newline recompiles all project modules (FE-21).
8. Outside my segment, but found here: the first or last erased wrapper type of a program changes the slice hash of code everywhere, `Platform.Cmd.none` included (FE-25).

## 2. Relations

| id | relation (X <= Y) | path | trigger edit -> what is redone | kind | stabiliser and its cost | mark, file:line | old id |
|---|---|---|---|---|---|---|---|
| FE-1 | module X <= bytes of its own source | itself | a comment or blank line -> M of X only; no S, no U | ARTIFICIAL (small) | hash the parsed module without positions; but `.ecot` holds positions, so it would go stale. Gain is one module | PROVED cases `comment`, `importcycle` (whitespace); `Builder/Build.elm:968` | - |
| FE-2 | module X <= the annotation of each value it asks import Y for | direct | the type of `Y.f` changes -> M of each X that names `f`. X's importers follow only if X's own asked part changes | ESSENTIAL | none needed; already per name | PROVED `narrow`, `constr`; `Compiler/IR/Canonical/Interface.elm:378`, `Builder/Build.elm:1706` | F-1, F-3 |
| FE-3 | module X, and each def that names `Y.f` <= the NAMES of type variables in `f`'s annotation | direct; through n modules whose exports are not annotated | `a` -> `elem` in the annotation of `Y.f`, or of a private helper of an unannotated `Y.f` -> M of importers, S of every spec whose def names `f`; output the same | ARTIFICIAL | hash with variables numbered by first occurrence, keeping their class (`number`, ...). See 3.1 | PROVED `tvar`, `helpervar`, `tvarchain`; `Compiler/IR/Typed/BodyHash.elm:668` | new (F-2 is gone) |
| FE-4 | the same <= the alias NAMES in the annotation | direct and through n | write a record out instead of its alias, or rename a private alias -> M of importers and of their importers, S of all defs that name these values; output the same | ARTIFICIAL | hash the expanded type; some passes stop at an alias, so not free. See 3.1 | PROVED `aliasname`, `privalias`; same lines | new |
| FE-5 | module X <= the fields of a record alias of Y that it never touches | through n; X need not import Y | `Model` gets a field -> M of every module whose asked annotations mention it; all its specs get new keys; U of all of them and of `List` specs at that type | ESSENTIAL for spec keys and layout; ARTIFICIAL for M | an alias by reference (name plus hash of the target) would make M cheaper, not S. In source: wrap the record in a closed custom type. See 3.2 | PROVED `field`, `wrapped` | F-1 (part) |
| FE-6 | module X <= the ORDER of fields in a record alias it asks for | direct, one level | fields change places -> M of X. S only where the record constructor is used (essential there) | ARTIFICIAL without the constructor | hash the order only when the alias is asked for as a constructor; small change | PROVED `fieldorder`, `fieldorder_ctor` | new |
| FE-7 | module X <= the WHOLE declaration of an open union, once one constructor (or `T(..)`) is asked for | direct | a constructor is added -> M of X though it only builds `Circle`; S only where the declaration is read (a `case` in this example) | ESSENTIAL for `case` (exhaustiveness, `numAlts`); REPRESENTATION for index and Normal/Enum/Unbox; ARTIFICIAL for code that only builds | record "built" apart from "matched"; building needs index, opts and argument types. Gain is M only | PROVED `newctor`, `enumadd`, `enumorder`, `enumbroken`; `Interface.elm:378-414`, `LocalOpt/Typed/Names.elm:225` | F-7 |
| FE-8 | build of X <= the constructor set | direct | a constructor is added and X has a `case` without wildcard -> the build fails | ESSENTIAL | cannot | PROVED `nonexh`; `Nitpick/PatternMatches.elm` | - |
| FE-9 | module X <= the expansion of an alias of Z inside constructor arguments of a union of Y | through 1; X does not import Z | `Rec.R` gets a field; X matches `Box.Open` with a wildcard -> M of X (its `.ecot` comes out the same), S of its spec | ARTIFICIAL for M here; the layout is essential for code that takes the field apart | alias by reference inside union declarations | PROVED `unionalias` | F-7 |
| FE-10 | module X <= ABSENCE of a name in an import with `exposing (..)` | direct | Y starts to expose a name that X writes bare. If it is X's own name: M of X, same output. If X takes it from another import: the build fails | ESSENTIAL (language rule) for the clash; ARTIFICIAL for X's own names | leave out names that X defines at top level; needs care with shadowing errors; gain is small | PROVED `vain`, `clash`, control `nonclash`; `Canonicalize/ImportUse.elm:1-40` | new |
| FE-11 | whole build <= ABSENCE of a second module of the same name | nothing but same program | `src/Char.elm` is added -> every module that imports `Char`, by default import too, fails | ESSENTIAL | cannot | PROVED `module_like_package`; `Builder/Build.elm:927-987` | new |
| FE-12 | def X.d <= final target of an alias chain | through n unedited modules, no M | `P3.f = P4.g1` -> `P4.g2` -> S of A.results, which names only `P1.f` | OPTIMISATION | stop chains at a module border: one more call or a later inline. Run-time cost unknown | PROVED `aliaschain` (P1 and P2 are not edited and not compiled), `ownalias` (also dev mode); `PreMono/AliasForward.elm:214` | F-15 |
| FE-13 | def X.d <= callee's arity before and after eta, size against `etaThreshold`, whether it is a constructor | through 1 (the arity after eta depends on the callee's own callees) | the body of C.mk grows past the threshold -> S of a def in a third module | OPTIMISATION, with a threshold | store the decision, change it only when the arity changes; or read only written arities. Loses eta on point-free wrappers, which matters for `IO`-style code; amount unknown | PROVED* `eta`; `PreMono/EtaExpand.elm:284, 1594`. My case `eta2` did NOT reproduce it (no third-module S) | F-16 |
| FE-14 | def X.d <= lambda-set signature of each global it names | through n; no M | `mk a = \b -> ..` gets a `let` before the inner lambda -> new spec keys for Core.mk and Mid.fs, S of A.results | OPTIMISATION | set "unknown" at module borders. Expected to cost direct calls; not measured | PROVED `arity`, PROVED* `sig`; `Monomorphize/Solver/ReadSet.elm:303` | F-20, F-21, F-22 |
| FE-15 | def X.d <= whether Y.f is recursive | direct | `touch` calls itself in one branch; type and arity the same -> S of all three defs of Mid that name it, and of `List.map` at it (logged read) | ARTIFICIAL as far as I can see | hash Define and Link->Cycle as one kind, if translation does not read the difference. I did not verify that | PROVED `selfrec`; `ReadSet.elm:230-280` | new (near F-9) |
| FE-16 | def X.d <= NAMES of its own local variables | itself | a parameter is renamed -> S of that def; no U | ARTIFICIAL (small) | number locals in `BodyHash`; but names are kept in stored bodies, so warm state != clean state | PROVED `local`; `IR/Typed/BodyHash.elm:21` | - |
| FE-17 | def X.d <= number of `Debug` function values in all modules that sort before X | nothing but same program | `Aa` gets an unused `List.map Debug.toString`; later a comment is added in `Zz` -> S and U of Zz.shows. A comment in `Zz` alone redoes nothing | ARTIFICIAL (counter) | restart `_dbgN` per definition, as `_kvN` and `_eta<n>` do. A few lines, no run-time cost. See 3.3 | PROVED `dbg_debug`, `dbg_both`, `dbg_zz` with `--optimize --debug`; `PreMono/TypedDebugValues.elm:42, 623` | F-17 (rest) |
| FE-18 | definition facts of module X <= ONE joint hash over all foreign globals X names | direct | any read fact of any of them changes -> the facts of the whole module are computed again; S only where a def's own hash changes | ARTIFICIAL (coarse key), cheap | one hash per definition; larger file, small gain | PROVED: in `opaquector` the facts of A are computed again and no def changes; `Monomorphize/Solver/DefFacts.elm:8-60` | - |
| FE-19 | definition facts of every package module <= ONE hash of all packages' typed artefacts | nothing but same program | one package or local package changes -> facts of all package modules computed again; the records should still hold | ARTIFICIAL (coarse key) | one hash per package | READ `Builder/Deps/Details.elm:~449`, `DefFacts.elm:19` | - |
| FE-20 | the whole definitions file <= names and arities of all kernel aliases | nothing but same program | a KERNEL package adds `f = Elm.Kernel...` -> file dropped, all facts computed again. User code cannot do it: `toUp = Char.toUpper` leaves the header the same | ARTIFICIAL (coarse key) | hash per kernel; hardly worth it | header unchanged PROVED `kalias`; the rest READ `DefFacts.elm:308`, `LssInfer.elm:2846` | N6 of passes.md |
| FE-21 | all project modules <= bytes of `elm.json`, config hash, `--kernel-package`, source of any local package | nothing but same program | a newline at the end of elm.json, or an added empty source directory -> M of all; output the same | ARTIFICIAL | compare the parsed file; then invalidate by what changed (a source directory only matters for lookups) | elm.json PROVED `elmjson_space`, `srcdir_add`; the others READ `Builder/Deps/Details.elm:645-715` | - |
| FE-22 | state of the build <= entry module | same program | another root -> its first build starts with no records and no facts; going back to the first root reuses all | ARTIFICIAL (key) | share records between roots by content key; belongs to the state design | PROVED `alt.py`, `second_root` | - |
| FE-23 | success of the build <= a `Debug` use anywhere, also in dead code | nothing but same program | an unused def gets `Debug.todo` -> a plain `--optimize` build fails | ESSENTIAL (language rule) | cannot; the check could be stored per module | PROVED `unreach`; `Builder/Generate.elm:964` | - |
| FE-24 | validity of a port or of the flags in X <= the types inside the payload | through n | a type of Y inside a payload gets a function field -> the build fails, in X's compilation or in the check after monomorphization | ESSENTIAL | cannot | READ `Canonicalize/Effects.elm` (`checkPayload`), `Monomorphize/PortTypes.elm` | F-10 (changed) |
| FE-25 | slice hash of any code that mentions a custom type <= whether the program has at least one erased wrapper type | nothing but same program | the only `type T = T Int` gets a second constructor -> U of `Platform.Cmd`, `Platform.Sub`, A and Mid, with identical fragments | ARTIFICIAL | put `printShapes` in the digest only for types that mention an erased one | effect PROVED `hiddenctor` against control `hid2to3`; the cause is READ `MonoOpt/EraseWrappers.elm:1274`, `GenerateMlir/Slices.elm:987` | new; codegen's segment |
| FE-26 | global graph <= every `.ecot` | same program | any build -> all files read and hashed; nothing redone | ARTIFICIAL (cost only) | hash stored beside the file | READ `Builder/Generate.elm:600-1130`, `Builder/GraphAssembly.elm` | F-11 |
| FE-27 | facts inside one module: scheme of an earlier group, group membership, group handle `_M$<first name>`, first use of a kernel | itself | a private function joins the recursive group of `f`, with a name that sorts first -> S of `f` and `g`; importers not affected | ESSENTIAL (group); REPRESENTATION (handle) | none needed; stays in the module | PROVED `cyclehandle`; kernel first use READ `Type/PostSolve.elm` | F-4, F-5, F-6, F-9 |
| FE-28 | module X <= presence of its `.ecot` | itself | file missing -> M of X only | ESSENTIAL | - | PROVED `ecot_gone` | - |

## 3. Relations that need explanation

### 3.1 Names in annotations (FE-3, FE-4)
```elm
-- Core                                   -- Mid (not edited, no annotation)
helper : item -> List item -> List item   g x xs = Core.viaHelper x xs
viaHelper x xs = helper x xs
```
Rename `item` to `thing`. `viaHelper` has no annotation, so its inferred type takes the name from `helper`, and `Core.eci` changes. `Mid` is compiled. If `Mid.g` has no annotation, its interface changes too, and so on (`tvarchain`: Core, Mid, Far and A all compiled, four specs translated, no unit generated). An annotation on `Mid.g` stops the chain at Mid (`tvarchain_ann`).

There are two hashes to change: the asked part (M) and `annotationW` (S).
- Cost for S: small, a renumbering in `BodyHash`. I know of no reader of variable names after type checking except the class prefix, but I did not search for one.
- Cost for M: an unedited module keeps an `.ecot` and `.eci` with the old names. Then warm files differ from clean files, and later error messages can show old names. The program is the same.
- Alias names are harder. `EtaExpand` counts arrows through aliases, but `TypedDebugValues` and `TypedKernelValues` stop at an alias. Expanding aliases in the hash is safe only if those passes expand them too.

### 3.2 Record aliases (FE-5) and the wrapper as cure
In case `field`, A, Core, Mid and Far are compiled, all their specs with the record get new keys, and so do nine `List` specs. Far never names Core. In case `wrapped` the record is inside `type M = M {...}`, exposed without constructors: only Core is compiled, and only Core's specs are translated. But the units of A, Far and Mid are generated again and their fragments differ. I did not look into why; the slice components that change are c1 and c4 (c1 alone for Mid). This is a change to the user's source, not something the compiler can do alone.

### 3.3 `_dbgN` (FE-17)
`Zz.shows xs = List.map Debug.toString xs` becomes `\_dbg0 -> ...`. When `Aa`, which sorts earlier, gets such a value, the same code in `Zz` becomes `\_dbg1`. Local names are hashed.
- The warm build keeps the stored entry for `Zz`, since its artefact and foreign facts are the same. The static hash in the warm definitions file is then the old one, and a clean build writes another (seen in `dbg_debug`). The comment in `DefFacts` that the results are functions of the module's bytes and foreign facts is not true here.
- The output is the same, so this is lost reuse and a warm/clean difference in the state, not wrong code.
- It needs `Debug.toString` or `Debug.log` used as a value, so it cannot happen in a plain `--optimize` build. Dev mode has the same counter; there I ran only the first step (`dbg_dev`), which shows no redone work, as in `dbg_debug`.

### 3.4 Private types in exposed signatures
A private type is not in the asked part. When it gets a constructor, no importer is compiled (`hiddenctor`, `opaquector`). Units can still be generated again, because the layout is part of a type's digest in the slice hash.

## 4. Looked for and not found, or off by default

- New unused export, new type, new private function, `T` -> `T(..)` for a type nobody asks more of, exposing list -> `(..)`: no other module compiled, no S, no U (PROVED `newexport`, `newtype`, `newprivate`, `expose_ctors`, `exposingall`).
- An annotation equal to the inferred type: nothing outside the module (PROVED `annsame`; the type there has no variables).
- Point-free against written parameter, same arity: S of that def only (PROVED `pointfree`).
- A module in the source directory that nobody imports: nothing (PROVED `unimported_module`).
- Two ports with one name in two modules: accepted when one is unused (PROVED `dup_port`); both used was not tried.
- New infix: only kernel projects can declare one (READ `Parse/Module.elm:120-152`).
- Solver-root indices in `.eci`: gone (READ `Compile.elm`).
- Numbers of MVars, arrows and lambdas: still run-wide, but normalised in every stored fact I read.
- Counts of record field uses: not on the typed path.
- Generated port codecs: gone.
- Pre-mono inliner: off (`inline.preMono`). `LiftClosedArgs`: census only. `inline.etaKernels`: off. `lss.maxSetSize`: 0, no cap. In dev mode eta and lambda sets are off, so FE-13 and FE-14 do not exist there; alias forwarding is on.

## 5. Old catalogue rows

| old | now |
|---|---|
| F-1 | changed: per asked name (FE-2, FE-5, FE-7) |
| F-2 | gone; what is left of the idea is names (FE-3) |
| F-3 | there (FE-2) |
| F-4, F-5, F-6 | there, inside one module (FE-27) |
| F-7 | there (FE-7, FE-9) |
| F-8 | there: a def depends on the interface of each global it names; it is the carrier of FE-3, FE-4, FE-12 to FE-15 |
| F-9 | there, inside the module (FE-27); its shadow outside is FE-15 |
| F-10 | changed: no generated codec; type checks remain (FE-24) |
| F-11 | there, cost only (FE-26) |
| F-12 | there in the run; not in stored hashes |
| F-13 | the cross-module part is gone (keys are per module, `AssignMVarIds.elm`); inside one module it remains |
| F-14 | changed: `main$flagsDecoder` only for flags of type `System.Environment` (READ `PreMono/EntryPrep.elm:60-242`); concerns the entry module |
| F-15 | there (FE-12) |
| F-16 | there (FE-13) |
| F-17 | changed: `_eta<n>` and `_kvN` per definition with `names.stable`; `_dbgN` still run-wide (FE-17) |
| F-20, F-21, F-22 | there (FE-14); members are written by stable key |
| F-23 | there: a callee's identity is in its callers' set members, by stable key. Seen in the spec keys of `arity`; the stamping code belongs to the monomorphization track |
| F-18, F-19, F-24 and later | monomorphization track |

## 6. Coverage

- Read in full: `Interface.elm`, `ImportUse.elm`, `Canonicalize/Environment/Foreign.elm`, `Canonicalize/Module.elm`, `LocalOpt/Typed/{Names,Module}.elm`, `GraphAssembly.elm`, `DefFacts.elm`, `ReadSet.elm`.
- Read in part: `Builder/Build.elm`, `Builder/Generate.elm`, `Builder/Deps/Details.elm`, `BodyHash.elm`, `LssInfer.elm` (signatures and kernel aliases, not the inference), `EtaExpand.elm`, `AliasForward.elm`, `AssignMVarIds.elm`, `EntryPrep.elm`, `TypedDebugValues.elm`, `Type/Type.elm` (naming), `Canonicalize/Effects.elm`, `Pipeline/Steps.elm`, `PortTypes.elm`, `EraseWrappers.elm`, `Slices.elm`.
- Header, or a few lines and a search: `TypedKernelValues.elm`, `PostSolve.elm`, `KernelTypes.elm`, `Nitpick/PatternMatches.elm`, `NormalizeLambdaBoundaries.elm`, `LiftClosedArgs.elm`, `Fresh.elm`, `LocalOpt/Typed/{Expression,DecisionTree}.elm`, `Canonicalize/{Expression,Pattern}.elm`.
- Not read: `LocalOpt/Typed/Case.elm`, `Canonicalize/LocalEnvironment.elm`, the solver, `PreMono/InlineSimplify.elm` (off).

## 7. What I am unsure of

- FE-15: whether translation needs the node kind. If it does, the row is REPRESENTATION.
- FE-13: my own case did not show it; I rely on the sibling's proof.
- FE-19, FE-21 for local packages, the kernel part of FE-20, and FE-24 are read, not run.
- FE-25: I showed the effect and read a cause that fits it. I did not dump the digests.
- Real programs may nearly always have an erased wrapper, so FE-25 may matter only in small tests. I did not count.
- All cases have at most six small modules. They show that a relation exists, not how often it is hit.
