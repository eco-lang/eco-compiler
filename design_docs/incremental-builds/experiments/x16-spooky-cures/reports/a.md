# Track `a`: how a type is stored (R27, R28, R29, R31, R54)

Marks: MEASURED = I ran it. READ = from the code or an earlier report. ESTIMATE = my judgement. No speed was measured.
"Site" = a place in the compiled program that builds a value of the type (counted in the program, not at run time).
"Self-compile" = the compiler compiling its own source, unchanged compiler unless said.

## Summary

| row | cure in one line | tried? result | what it costs | remaining spookiness |
|---|---|---|---|---|
| R54 | keep the old description only of types that erasing changed | yes, works | nothing found | none |
| R31 | in a cycle, drop the least key *of the cycle* | yes, works | nothing found | none of its own |
| R27 | let a tagged type be the payload of a nullable one; give `Nothing` a fixed word | yes, works | new rule in 4 invariants; text +0.43 % with the simple version | none of its own; tagging still asks the R29 questions |
| R28 | decide for each `Box x`, not for `Box` | yes; **wrong alone**, right with a complete list of meets | about 130 lines | the R29 questions, now for one instance |
| R29 ports | drop the rule | yes; works but for wrappers in flags built by name | a few lines of C++, not built | none |
| R29 unknown types | stop losing types in recursive functions and `let` values | yes; works in small programs, partly in the compiler | value used at two types is computed twice | one more cause, open |
| R29 kernels | a fixed form that C++ knows; convert at the call | **no**, design only | C++ in about 20 files | all of it, until built |

**Can the form be decided from the declaration and the fixed list of kernels alone?** For R27, R28, R31 and R54: yes, apart from what they share with R29. For R29: ports yes. Kernels yes, once C++ knows the short form. Unknown types: only when the monomorphizer never loses a type. It is much closer now, but not there.

## The cures together

`a-all2` holds all of them (`a-all` is the same without the `let` part of R29). About 490 lines added and 198 removed, of which over 150 added lines only print my statistics.
MEASURED:
- All ten cases: only the edited module, new units and type descriptions are generated. Warm build == clean build in all.
- 764 test programs: same output as the unchanged compiler (the same 18 fail their check with both). Ports with a host: the same 39 of 46 pass.
- Self-compile: 66,796 -> 65,921 functions; text 142.29 -> 141.72 MB (-0.4 %); 9,106 functions differ.
- The compiler built with the new forms compiles the whole compiler to exactly the bytes the original writes. While doing so the garbage collector reclaimed 105,093 MB in place of 105,775 (-0.6 %), and 2.7 % fewer objects survived (one run each).

| self-compile, types (sites) | today | `a-all2` |
|---|---|---|
| erased wrappers | 1,137 (3,669) | 1,119 (3,656) |
| wrappers kept for reasons other than kernels | 60 (214) | 10 (42) |
| nullable | 771 (7,280) | 755 (7,187) |
| tagged | 880 (5,116) | 931 (8,012) |
| lost to kernels, `Maybe`-like | 32 (937) | 32 (919) |

There are fewer types in all with `a-all2` (6,802 custom types against 6,977), because copies for unknown types disappear. So a smaller number in the first and third line is not by itself a loss. I did not check type by type.
**So the gain is stability, not speed.** The big losses in the compiler (`Maybe String`, `Decoder`) are due to kernels and are still there.

**Order I recommend:** R54 and R31 now. Then the missing meets (they fix wrong output, see below) with R28. Then R27 as (B). Then ports with the C++ fix. Then the `let` part. Kernels last, as a project of their own.

## Surprises: valid Elm programs that go wrong in the unchanged compiler

All MEASURED with `/tmp/ic/bin/eco-cur`. They come from the same missing pieces as the rows above.
1. **`Nothing` becomes `Just ""`.** `min/src/Min.elm`, a short program: a tail-recursive `loop n m` that does `let r = Nothing in loop (n - 1) r` with `m : Maybe String`. Prints `"Just "`; right is `"Nothing"`. Wrong with and without `--optimize`.
   Cause: the arguments of a tail call are not in the list of meets. Fixed by the added meets (`a-r28b`, `a-all2`).
2. **`Just "1"` arrives as something else.** `t/TailMaybe.elm`: a `Maybe` passed around in a recursive polymorphic function, or put in by `{ r | x = .. }`. Prints `J\0` for `J1`. Fixed by `a-r29b` alone.
3. **The wrong record field is read.** `ext/src/E2.elm`: a function on `{ a | payload : Int }` with a local recursive helper. Prints `[1,7]`; right is `[1,2]`. **Not fixed by any of my variants**; I did not look for the cause.
4. **The compiler crashes** ("unify-mismatch") on `dup/src/Dup.elm`: `let r = { a = Nothing, n = k } in ( s r, i r )`, with `r` used at two types. Fixed by `a-r29c`.

With the option `repr.validate` on, programs 1 and 2 still compile and nothing is reported.

## Words used below

Eco normally stores `Just x`, or any constructor with fields, as a small heap object. Three shorter forms avoid the object.
- **Erased wrapper**: `type Box a = Box a`. The box is not built. `Box x` is just `x`. (`MonoOpt/EraseWrappers.elm`)
- **Nullable**: `Maybe`, and user types of that shape. `Just x` is `x`. `Nothing` is a special word, the *null word*, that no `x` can be. (`MonoOpt/NullableMaybe.elm`)
- **Tagged**: `type Shape = Circle String | Square String`. `Circle s` is the pointer to `s` with the constructor's number written in spare bits of the pointer. (`MonoOpt/TaggedUnions.elm`)

All code must agree on the form of a type. So the form is chosen once for the whole program, and every question asked while choosing is a chance for a spooky relation.
Two inputs come from the whole program:
- **Kernels.** C++ code that takes a `Maybe` apart expects the ordinary form. `KernelVisible.elm` collects the types that kernels in use touch.
- **Meets.** The compiler sometimes records two types for one value, for example `Maybe String` at one place and `Maybe t0` (t0 = "unknown") at the next. Both places must store it alike, but `Maybe t0` cannot be nullable. (`Monomorphize/RepresentationMeets.elm`)

## R54: the first erased wrapper makes every unit "changed"

**Example.** Module `Q` has `type W = W String | Other`. Someone deletes `Other`. `W` is now a wrapper, the first one in this program that can be erased.
Every unit that mentions any custom type, even in packages, is generated again. The bytes that come out are the same as before.

**Why it happens.** After erasing, the pass keeps the old descriptions of the types too, because `Debug.toString` must still print `W "x"`.
It keeps them for all types, not only for those it changed (`EraseWrappers.elm:1273-1278`). With no erased wrapper it keeps none.
The cache key of a unit includes the kept description of each type the unit mentions (`Slices.elm:987-1015`).

**The spooky question.** "Is at least one wrapper erased anywhere?"

**Cure.** Keep the old description only of a type whose description the erasure changed. Every reader already falls back to the current description when there is no old one (`Layouts.describedShapes`).
So `finish` calls a new function `changedShapes old new` in place of keeping everything. The key of a unit then depends only on the types it mentions.

**Tried?** Yes, variant `a-r54`, about 30 lines.
- Case `first-erased` (MEASURED): before, `A`, `Other`, `Platform.Cmd` and `Platform.Sub` were generated for nothing. Now only `Q` and its type description.
- Case `hiddenctor` (MEASURED): before, `A`, `Mid`, `Platform.Cmd`, `Platform.Sub` for nothing. Now only `Core`, `Far` (which uses the function that changed) and a type description.
- 764 test programs: same output, and the same MLIR in all 764. Self-compile: all 66,796 functions identical.

**Cost.** None found. A little less is kept in memory (READ). **Risk.** Very low. **Other cures** are not needed. **Left over:** nothing.

## R31: which type of a cycle loses its short form

**Example.** `type AA = NA | CA BB` and `type BB = NB | CB AA`. Both look like `Maybe`. They cannot both be nullable: `CA (CB NA)` would then be the very same word as `NA`.
So one of the two must be stored in the ordinary way. If a module `Aaa` adds `type Opt = None | Some BB`, the choice flips, and the code of `AA` and `BB` changes although nobody touched them.

**Why it happens.** `assignNullWords` (`NullableMaybe.elm:176-231`) walks all candidate types in the order of their keys, and follows payloads. It drops the type at which it first *entered* the cycle.
`Aaa.Opt` sorts first, so the walk enters through `BB`.

**The spooky question.** "Which type of the whole program has the least key?"

**Cure.** When the walk finds a cycle, drop the member with the least key *of that cycle*. A candidate has exactly one payload, so it lies on at most one cycle, and the members of the cycle are all found through the declarations.
This is still a tie-break, but only among types that already depend on each other. Nothing outside the cycle can change it. The global sort goes away.

**Tried?** Yes, variant `a-r31`, about 35 lines (also inside `a-r30` and `a-all`).
- Case `cycle-elect` (MEASURED): before, unit `Cyc` changed although it was not edited. Now only the edited module and a type description. The control case is unchanged.
- 764 test programs: same output, same MLIR. My program `Cyc.elm` (cycles of 1, 2 and 3 types, and a type outside pointing in): right.
- The compiler itself has no such cycle ("recursive 0", MEASURED), so its code cannot change. I did not run `self.py` for this variant.

**Cost.** None. **Risk.** Very low. **Left over:** whether a member is a candidate at all still depends on R29.

## R27: the first `Maybe Shape` anywhere changes how `Shape` is stored everywhere

**Example.** `type Shape = Circle String | Square String`. `Shape` is tagged: `Circle "a"` needs no object. Then module `Far` writes one function that returns `Maybe Shape`.
From that build on every `Circle` and `Square` in the program is a heap object again. `Make`, `Take` and others, never edited, get new code.

**Why it happens.** `Maybe Shape` becomes nullable, so `Just (Circle "")` is the word of `Circle ""`. When the rule was written, that word could be the same as the word for `Nothing`:
the empty string is itself a special word, and `Circle` has number 0. So the rule says: if a type is the payload of a nullable type, it may not be tagged (`TaggedUnions.elm:107-129, 163`, the reason "nullable-payload").

**The spooky question.** "Does anyone, anywhere, use `Maybe` of this type?" It runs backwards: `Shape` depends on a type that uses it.

**Cure.** Let both forms exist together. A type may depend on the types inside it, never on a type around it.
1. Decide which types are nullable, without looking at tags. 2. Decide which are tagged, without looking at `Maybe`. 3. Choose the null words last.
For the null word there are two ways, both free of clashes:
- **(A) `a-r27`**: a tagged type with n constructors uses the numbers 0 to n-1 in its words, so `Maybe Shape` takes the empty-string word with number n. The compiler already has these *spare words* for `Maybe String`.
- **(B) `a-r30`, recommended** (the name of the variant has nothing to do with row R30): the null word of a nullable type is a fixed one: number 1023, or 1022 for `Maybe (Maybe x)`, and so on. Tagged types may have at most 768 constructors.
  With (A) the code of `Maybe Shape` still changes if `Shape` stops being tagged for some other reason. With (B) it does not. (B) also removes the search for a free word, and it is a precondition for the kernel half of R29.

**Is it sound?** Every test for `Nothing` compares the whole word (`eco.is_word`), so a tagged pointer cannot be mistaken for it. The runtime's readers do the same (`RuntimeExports.cpp:4789`, `TypeGraph.cpp:349`, `DynamicBuilder.cpp:637`).
`==` on strings ignores a spare word unless its number is 0 (`Utils.cpp:148-155`), READ. The invariants MONO_033, MONO_035, REP_CONSTANT_003 and HEAP_085 state the old rule and need new text.
One small loss: a program that embeds Elm asks for the *order* of the two constructors of a user type like `Opt = No | Yes Shape`, and that is read off the kind of null word (`EcoValue.cpp:1008-1018`, `beginCtorIndex`). With a spare word the order is lost. One bit of the description is free to hold it. Not done.

**Tried?**
- Case `maybe-untags` (MEASURED, both variants): before, `Make`, `Take`, `T`, `A` changed as well, and `Pass` was generated for nothing. Now only `Far`, the new unit `elm/core:Maybe`, and a type description.
- 764 test programs: same output for both. MLIR differs in 1 (A) and 57 (B). The tests hardly touch this mix, so I wrote `t/NullTag.elm` (`==`, `Dict`, `Maybe (Maybe ..)`, `Circle ""`): right with both.
- (A) is about 50 changed lines, (B) about 100, and (B) contains the R31 cure.
- The first build of (B) crashed. The cause was not the cure but an old compiler bug, see surprise 3.

**Cost.** Self-compile (MEASURED). (A) alone: 66,796 functions before and after, text 142.29 -> 142.90 MB (+0.43 %), 2,102 functions differ. (B) was only measured inside `a-all`.
Today 165 types with 7,006 sites are refused a tag for this reason (`MonoExpr` 948, `MlirType` 749, ..). In `a-all` tagged types go from 880 (5,116 sites) to 937 (7,558 sites). Many of the 165 stay untagged: they also meet an unknown type (R29).

**Alternatives.** *Never tag a type that could be a payload*: every type could be, so tagging would end. *Never make `Maybe` of a tagged type nullable*: also free of spookiness, but `Just (Circle x)` then needs an object: worse in every case.

## R28: one odd use of `Box` stops `Box` being erased at every type

**Example.** `type Box a = Box a`; module `Make` uses `Box Int`, erased. Elsewhere someone writes `type T = T (Box T)`. Now `Box Int` in `Make` is a heap object again.

**Why it happens.** Three conditions stop erasing, and each is applied to the *name* `Box`, not to `Box Int` (`EraseWrappers.elm:710, 808, 548-585`):
a kernel touches some `Box ..`; some `Box ..` contains itself; some `Box ..` meets an unknown type (for `Debug.toString`).

**The spooky question.** "Is there *any* instance of `Box` in the program for which erasing is impossible?"

**Cure.** Ask it for each instance: `Box Int` is judged by what is true of `Box Int`.
- "Contains itself" follows only the declarations, so it is a plain fact about one type.
- "A kernel touches it" and "meets an unknown type" are asked for the instance (`isVisibleInstance` in place of `isVisible`). These two still look at the program: they are the R29 question, now for one instance. A complete cure needs R29.
- If two instances of `Box` meet, and one keeps its box, the other must too. The old rule gave this for free. The new one needs `consistentWith` to look at wrappers that are not erased as well.

**Is it sound? Not alone: I broke it.** The first version (`a-r28`) passed all 764 test programs and then printed `Ctor0 "1"` for `"1"` in my program `t/TailMeet3.elm`.
The reason: the list of meets is not complete. It leaves out arguments of tail calls and new values in `{ r | x = .. }` (`RepresentationMeets.elm`, module comment). While all `Box ..` had one form, that did no harm.
The second version (`a-r28b`) collects those meets too (about 45 lines), and the same program is right. **R28 must not be built without that.**

**Tried?** `a-r28b`, about 130 lines added and 75 removed, with the meets and the first part of R29.
- Cases `rec-unerases-int`, `rec-unerases-str`, `unerase-ctl`, `fn-wrapper2` (MEASURED): before, `Make`, `Pass`, `A` (and `Defs`, `User`) changed. Now only the edited module, the unit of `Box` itself (it gets the constructor for the odd instance), and type descriptions.
- 764 test programs: same output, same MLIR. My programs: right.

**Cost.** Self-compile with `a-r28` (MEASURED): 66,796 -> 66,749 functions, text 142.29 -> 142.24 MB, 1,156 functions differ. So it erases a little *more* than today.
Today 1,137 of 2,310 wrapper instances are erased (3,669 of 6,469 sites). 1,113 are kept for kernels, nearly all `Bytes.Decode.Decoder` and `JsArray`. 60 instances (214 sites) are kept for the other reasons, and only those could gain.

**Alternative.** *Never erase a wrapper with a type parameter*: no spookiness, but most of the gain is lost. *Fixed list of kernel types*: good for the kernel question, see R29.
**Left over.** An instance meeting an unknown type, and a kernel touching an instance: as R29. The unit tests `EraseWrappersTest` and `RepresentationTest` call the old signatures and must be changed; I did not run them.

## R29: a port, a kernel or an unknown type anywhere stops `Maybe String` being nullable everywhere

**Example.** Module `Look` uses `Maybe String`: `Just s` is `s`, no object. Someone adds `port setName : Maybe String -> Cmd msg` to `A`. `Look` is generated again and now builds an object for each `Just`.
The same happens after the first `Regex.find` (its matches hold `Maybe String`), or after an ordinary `let r = { name = Nothing } in save r`.

**The spooky question.** "Does a `Maybe String` anywhere reach a port, a kernel that knows `Maybe`, or a place where the compiler does not know the type?" These are three separate causes, and each needs its own cure.
(`NullableMaybe.elm:511` and `:525-550`; `KernelVisible.elm:282-288, 385-389`)

**How much is lost today** (MEASURED, self-compile; `Maybe`-like types with a payload that could be nullable):

| | types | sites |
|---|---|---|
| nullable | 771 | 7,280 |
| lost to kernels | 32 | 937, of which `Maybe String` 683 |
| lost to unknown types | 45 | 807 |
| lost to ports | 0 | 0 (the compiler has no ports) |

In the compiler `Maybe String` is lost to `Regex` (submatches); 27 other types are lost because `Bytes.decode` returns `Maybe a`.

### Ports and flags: no conversion needed, just drop the rule
Since the native port work the runtime reads and builds port values from a *description* of the type, and that description covers all three short forms. The rule is left over from before.
**Cure:** ports and flags no longer mark types (`KernelVisible.elm`; `Platform.leaf` moves to the harmless kernels in `Visibility.elm`). **Tried:** `a-r29`, about 25 lines.
- Case `port-unnulls` (MEASURED): before, `Look`, `elm/core:Maybe` and `A` changed. Now only `A`.
- 46 port and flags programs run with a real host: 39 pass, the same 39 as with the unchanged compiler; the other 7 fail with both, because of my harness. 5 port programs of my own that echo short forms: same output. 764 test programs: same output, MLIR differs in 16. Self-compile: identical.
- **One failure found.** A host that builds a value *by constructor name* (`eco_begin_ctor "W"`) for an erased wrapper gets "not a custom type". My flags program with `type W = W Int` shows it. `beginCtor` skips the erased type before it looks for the name (`DynamicBuilder.cpp:299-307`, `peel`).
  It must first try the wrapper's own name. That is a few lines of C++. I did not build them. `Maybe`, tagged types and records in flags work.

### Unknown types: stop producing them
A value cannot be converted cheaply once it sits inside a list or a record. But the types are not really unknown: Elm's type checker knew them, and the monomorphizer (the pass that copies each function per type) lost them. I found two causes:
1. **Recursive functions.** Each `let` starts a new scope for type variables. For a normal function the names are tied together again through a table. For a function in a recursive group the table was looked up under the name of the *group*, and nothing was found (`PreMono/AssignMVarIds.elm:573-581`).
   `case .. of` on an expression is a hidden `let`, so this is common. **Cure:** look up the name of the function. About 30 lines, `a-r29b`.
2. **`let r = { a = Nothing } in f r`.** `r` has type `{ a : Maybe x }` for any x. Functions bound by `let` are translated once per type of use. Other values were not, so x stayed unknown (`Solver/Translate.elm:5174`). **Cure:** if the type of the value is still open after it is translated, translate it once per type of use, as functions are. About 85 lines, `a-r29c`. If a use has a type that does not fit (a record with fewer fields), leave the `let` as it was.

**Tried** (MEASURED):
- Case `meet3`: before, `B`, `elm/core:Maybe` and type descriptions changed (8 of 24 units). Now only `C`, which was edited, and type descriptions.
- Ten small programs with everyday uses of `Maybe`: in 7 of them the unchanged compiler loses the short form. With cause 1 cured, 2 are left; with both cured, none.
- 764 test programs: same output with `a-r29b` and with the final `a-r29c`. Two earlier versions of `a-r29c` crashed 6 and 8 tests (`RecordNarrow..`), because of such records.
- **Two flaws remain in `a-r29c`.** (1) A value used at *two* types is computed twice, and a `Debug.log` in it prints twice (my program `dup/`). The unchanged compiler crashes on that program, so nothing gets worse there, but I did not prove that for all programs. (2) When it gives up, the rest of the `let` has been translated for nothing, and is translated again. Nested, that could double each time (READ). Two test programs with up to 14 such lets did not show it.
- **Not a full cure for the compiler itself.** In the self-compile the functions that cause such a meet for a `Maybe` go from about 28 to 9, but types lost this way only from 45 (807 sites) to 44 (677 sites). `Maybe Point` is freed. `Maybe MonoType` (232 sites) is not.
  Seven of the 9 have the same shape: a `Bytes` decoder of a `Maybe`, passed where a decoder of an unknown type is expected. A small program did not show it. **This third cause is open.**

### Kernels: use a fixed form (not built)
A kernel written in C++ takes `Maybe` apart. Which kernels do so is a fixed list (`IR/Kernel/Visibility.elm:431-620`), but whether one of them is *used* is a question about the program.
**Cure:** with the fixed null word of `a-r30`, "is `Maybe t` nullable" becomes a function of `t` alone once ports and unknown types are cured. Then C++ can know the form too:
- The kernel returns `Maybe` itself (`String.uncons`, `Url.percentDecode`, `Bytes.decode`, `Regex.fromStringWith`, a few more): the compiler converts the result at the call. The kernel's result gets a private type, always stored in the ordinary way; `case result of Just x -> Just x; Nothing -> Nothing`. The object is built today as well, so nothing gets slower.
- The `Maybe` sits inside something (`Regex` matches, `Http` tracker, node namespace, `Tls.info`, `HttpServer`, `Terminal`, `Stream`, `FileSystem`): change the C++ to build and read the short form. A search finds about 20 C++ files that make a `Maybe` (READ), so this is a job of days, not hours (ESTIMATE).
**Why I did not build it:** the first part alone does not free `Maybe String` in the compiler (`Regex` needs the second), and the second needs a new runtime.
**What must be found out first:** whether any list or C++ helper builds `Nothing` for a type it does not know; and what to do when the short forms are switched off in the configuration.
**Alternative that is ready today:** treat the fixed list as always used. `Maybe String` would then never be nullable: no spookiness, but in a program without such kernels it is a loss. For `Maybe ( Char, String )` (only `uncons`) that is the right answer, because hardly anything else uses it.

**Risk.** Ports: low, after the C++ fix. Unknown types: medium, because the monomorphizer is changed for all programs. Kernels: high, since a C++ helper that is forgotten gives wrong data, not an error.
As long as one cause of unknown types is left, the check for meets must stay, and with it some spookiness.

## What I did not check

- The unit tests in `compiler/tests` (`EraseWrappersTest`, `RepresentationTest`, `NullableMaybeTest`, `TaggedUnionsTest`, `RepresentationMeetsTest`). Some call functions whose signatures changed, so they will not compile as they are.
- The JVM backend. The short forms are switched off there (`Config.elm:1137-1141`, READ), but the monomorphizer changes of R29 do reach it.
- Whether the list of meets is complete *now*. I added what I found missing. A check that fails when two views of one value differ would be worth more than the next patch.
- macOS, Windows, dev mode for the variants, and speed.
- Invariants to rewrite: MONO_031, MONO_032, MONO_033, MONO_035, REP_CONSTANT_003, HEAP_085.

Files: patches in `/tmp/fix/v/a-*/changes.patch`; programs in `/tmp/fix/a/{t,min,dup,ext,chain,fl,mv}`; results in `/tmp/fix/a/{cases,mine,mv,ports,e2e,self}-*.txt`, `an4-all2.txt`.
