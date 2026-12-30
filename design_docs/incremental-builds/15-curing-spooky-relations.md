# 15: Curing the spooky relations between compilation units

**Status:** built into the compiler, 2026-12-28 (`plans/spooky-relation-cures.md`; not committed yet). **Sections 11 and 12 say what was built, what differs from the text below, and what it costs. Section 12, the follow-up, closes what section 11 leaves open (R29, R42) and is the latest.** Sections 1 to 10 are the research of 2026-12-27 and describe the compiler before that; "today" there means the old compiler, and its numbers are those of the prototypes.
**Spooky** means: an edit in one module changes the code of another, and neither needs to import the other. The 27 relations come from `14-relations-between-units.md`; the R numbers are the same.
**Evidence:** `experiments/x16-spooky-cures/`: five reports, all patches, the test programs and the scripts.

## 1. The answer in short

1. **23 of the 27 are cured in their test cases,** by prototypes that were built and tried. Two more turned out to be harmless (R36, R44). **R29 and R42 are cured only in part.**
2. **The cures work together.** One compiler holds all of them. All 764 test programs behave as before, and in 24 of 25 cases no unrelated module is touched any more. The 25th shows R35, which is not one of the 27.
3. **They cost no measurable speed.** The compiler built with all cures compiles itself about 1 % faster than today's (within the noise in elapsed time, 3 % less processor time), and its program code is 0.7 % larger.
4. **Most cures remove code or a question,** rather than add a mechanism. Most of these relations were never needed.
5. **The search found eight bugs in today's compiler** on valid Elm, four of them silent wrong answers. Prototype fixes exist for seven (section 8). They should go first.

| | The compiler asks the whole program ... | It should ask ... | Cure | Built? | What is left |
|---|---|---|---|---|---|
| **How a type is stored** | | | | | |
| R27 | does anyone use `Maybe Shape`? | how is `Shape` declared? | let both short forms exist together | yes | what R29 leaves |
| R28 | is any use of `Box`, at any type, awkward? | is *this* `Box Int` awkward? | decide per type, not per name | yes, needs a fix with it | what R29 leaves |
| R29 | does `Maybe String` meet a port, a kernel, or an unknown type? | (nothing) | three separate cures | ports and most unknown types | **kernels**, one unknown-type cause |
| R31 | which type is first by name? | which is first *in this cycle*? | search only the cycle | yes | nothing |
| R54 | is there any erased wrapper? | was *this* type changed? | keep notes only for changed types | yes, **free** | nothing |
| **The same function used twice** | | | | | |
| R36 | which other types was it asked for? | (nothing) | none needed: no effect on output | tested | nothing seen |
| R37 | is there exactly one version that fits? | does the declared type allow only one? | read it off the declaration | yes | 8 calls |
| R38 | do all versions agree? | (nothing: the answer is not used) | do not write it down | yes, **free** | nothing |
| R42 | which copy of the lambda is first? | where was it written? | call the copy at its home | **partly** | about 70 % of fast lambda calls |
| R44 | did it ever go through itself? | (nothing) | none needed: no effect found | tested | nothing seen |
| R45 | does any caller want the parts? | can the function give the parts? | decide from its own body | yes | nothing |
| R46 | does it have another special version? | (nothing) | allow both | yes, **free** | the first user adds a function |
| R47 | is it ever used as a value? | (nothing) | fast worker plus small wrapper | yes | nothing |
| R48 | does anyone call it with a wrong type? | (nothing) | do not make such calls | yes | nothing |
| R49 | does it have exactly one caller? | (nothing) | one unit per function, no special permit | yes | `eco make` grouping |
| **Function values** | | | | | |
| R19 | which lambdas arrive here, and what are their numbers? | is it exactly one? | keep names only for one | yes | that one name (R35) |
| R40 | what does anyone store in this constructor? | (nothing) | give constructors a type without such notes | yes | nothing |
| R41 | ... or in any constructor *with this name*? | (nothing) | gone with R40 | yes | nothing |
| R50 | does any unknown call pass n arguments? | how many does the function take? | always make the entries | yes | nothing |
| R76 | who else is in this list? | (nothing) | describe `C.f` as `C.f` | yes | nothing |
| **First by name, or numbered** | | | | | |
| R51 | which type variable is first? | (nothing) | a reserved number | yes, **free, fixes a crash** | nothing |
| R52 | who is first to wrap this kernel function? | (nothing) | call the kernel, or a wrapper named after it | yes | nothing |
| R53 | who else has this constant? | what does my module contain? | name = module + content | yes | nothing |
| R57 | how many `Debug` values come before me? | how many in this definition? | count per definition | yes | nothing |
| **First of its kind** | | | | | |
| R55 | does anyone compare functions? | (nothing) | a constant | yes | nothing |
| R56 | does anyone else use `++` on lists? | (nothing) | the helper gets its own unit | yes | nothing |
| R77 | was any `case` folded anywhere? | (nothing) | always keep the result | yes, **free** | nothing |

**The common pattern.** Sixteen of these questions need no answer at all: the compiler asked something it did not have to know. Most of the others have a local version that gives nearly the same result.
Only two relations resist: R29 (the C++ kernels know one fixed form of `Maybe`) and R42 (a lambda that was copied has no natural home).

## 2. How a type is stored

Eco normally builds a small heap object for `Just x` or `Box x`. Three short forms avoid it. *Erased*: `type Box a = Box a` is stored as just the `a`.
*Nullable*: `Just s` is stored as `s`, and `Nothing` as a special word. *Tagged*: `Circle s` is the pointer to `s`, with the constructor's number in spare bits.
All code must agree on the form, so it is chosen once for the program.

### R27: the first `Maybe Shape`
```elm
type Shape = Circle String | Square String      -- tagged: no object
far : Int -> Maybe Shape                          -- added in some other module
```
**Why.** `Maybe Shape` becomes nullable, so `Just (Circle "")` is the same word as `Circle ""`. That word could be the one that means `Nothing`. The compiler avoids the clash by giving up the tags of `Shape`, in every module.
**Cure.** `Nothing` gets a fixed number that no tag uses (1023 for `Maybe x`, 1022 for `Maybe (Maybe x)`; tagged types may have up to 768 constructors). Then both forms exist together, and a type depends only on what is *inside* it, never on what is around it.
**Result.** Only the edited module changes. More types can be tagged: 931 in place of 880 in the compiler, with the other storage cures.

### R28: `type T = T (Box T)`
**Why.** `Box` cannot be erased in a type that contains itself. The rule is applied to the *name* `Box`, so `Box Int` in another module becomes an object again.
**Cure.** Judge `Box Int` by itself.
**Warning.** The first version passed all 764 test programs and was still **wrong**. The compiler's list of places where two views of one value meet is incomplete: it leaves out arguments of tail calls and new values in `{ r | x = .. }`.
With those added, R28 is right, and it also fixes bug B3 below. R28 must not go in without them.

### R29: `Maybe String` meets a port, a kernel or an unknown type
Three causes, three cures.
- **Ports.** The rule is left over from before the runtime could read the short forms. Cure: drop it. Built. A host that builds an erased wrapper *by constructor name* in flags then fails; that needs a few lines of C++, not built.
- **Unknown types.** Elm knows every type, but the monomorphizer loses some, in recursive functions and in `let r = { a = Nothing } in f r`. Cure: stop losing them. Built. In the compiler itself 9 functions still lose one, for a third cause that was not found.
- **Kernels.** C++ code that takes a `Maybe` apart expects the ordinary object, so one `Regex.find` anywhere makes `Maybe String` an object everywhere. Cure: with R27's fixed word, C++ can know the short form too. **Not built.** It touches about 20 C++ files, and a forgotten one gives wrong data, not an error.

### R31: a cycle of nullable types
`type AA = NA | CA BB` and `type BB = NB | CB AA` cannot both be nullable. The compiler drops the one at which its walk *enters* the cycle, and the walk starts at the first type of the whole program. **Cure:** drop the first *of the cycle*. No cost found.

### R54: the first erased wrapper
The compiler keeps the old description of types, so that `Debug.toString` still prints `W "x"`. It kept them for *all* types as soon as one was erased, and they are part of the cache key. **Cure:** keep only those that changed. Output identical.

## 3. The same function used twice

### R37: exactly one version
`Mid` gets `Lib.fst3 n` as a function value, where `fst3 : a -> Int -> Int`. While the program has one compiled version of `fst3`, `Mid` can call it directly. When another module uses `Lib.fst3 "x"`, there are two, and `Mid` falls back to a slow general call.
**Cure.** (a) Call directly only if the *declared type* allows one version: `add : Int -> Int -> Int` does, `fst3` does not. (b) Stop making extra versions that differ only in who else was in the same list.
**Cost.** (a) loses 1,826 of 30,067 direct calls through function values in the compiler. (b) gains 93, and removes 825 functions.
**Alternative rejected:** naming the version in the note would let some programs create versions without end.

### R38: a note nobody reads
The same kind of note is also written on ordinary calls, which never use it, and it is part of the cache key. **Cure:** leave it out. Output identical.

### R42: which copy of a lambda
A small function that contains a lambda is copied into its callers, so the lambda exists several times. A direct call must name one copy, and takes the first by name.
**Cure.** Call the copy in the function where the lambda was *written*. That works if this function takes and returns no functions, because then it has one version per type.
**This is a partial cure.** It frees about 30 % of the fast lambda calls. Doing it for all would lose 62 % of the fast calls. A full cure needs a copy that can be named without knowing who uses it; that is not designed.
It also needs a new check that all copies capture the same values in the same order.

### R45: a caller that wants the parts
```elm
f : ( Int, Int ) -> Int -> ( Int, Int )
z n = let ( p, q ) = F.f ( n, 9 ) 3 in p * q      -- added in Z: wants the RESULT in parts
```
**Why.** `f` can have a version that returns the two parts, or one that takes them, not both, and only if some caller wants it. X used the second. Z's edit creates the first, the second disappears, and X builds a tuple again.
**Cure.** Decide from `f`'s own body, and allow both. **Cost.** More special versions exist (1,315 before, 5,163 after), and 6,369 calls in place of 1,809 go through a small extra function.
It made no measurable difference to speed. If it ever does: let the plain function keep its own body, and the back end drops unused versions. Not built.

### R46: hashing a result
`Hash.hashed (G.g x)` uses a version of `g` that leaves room for the hash. It was forbidden if `g` had one of R45's versions, which strangers decide. **Cure:** allow it, one line. The compiler's own output is identical.

### R47: a list function used as a value
A function such as `b k n = (n * k) :: b k (n - 1)` has a fast form that every caller must know about. A call through a function value cannot know, so *one* such use switched the fast form off for everyone.
**Cure.** The fast body becomes a worker. A small function with the old name calls it, and callers never change. 86 functions in the compiler become fast, in place of 30. **Only together with the fix for bug B1**, which this would otherwise expose more.

### R48: `H.mk s` in place of `\k -> H.mk s k`
**Why.** The back end loads the captured `s` as a plain number, so the call has the wrong type. The analysis then says "called in a way I do not understand", and every caller of `H.mk` loses an optimisation.
**Cure.** Load `s` with its true type, 8 lines. Wrongly typed callees fall from 4,188 to 0.

### R49: a second caller
A function with one caller is put in that caller's unit, and gets a generous inlining limit. **Cure:** give each function its own unit in `eco run`, and drop the special limit.
**Cost.** About 9.5 % more units; in small programs up to 10 % more object bytes. Start-up of `eco run` is 2 to 3 ms longer for a small program. `eco make` groups code by other whole-program rules (R60), which this does not touch.

### R36 and R44: not spooky after all
- **R36** (which of several equal versions is kept): the choice was reversed, and not one byte of output changed, in the compiler and in 764 programs. Keep a test for it.
- **R44** (recursion through a function value): 26 programs built to show it lost no fast call. The mark it leaves is needed to stop an endless chain. Leave it.

## 4. Function values

For each function type the compiler notes *which* functions can be there. If exactly one can, the call becomes direct. These notes are part of a function's name, so they carry names across the program.

### R19: a new lambda elsewhere
`C.mkAdd` returns one of two lambdas; `B` passes the result to `G.each`. The version of `G.each` is then named after "lambda 0 or 1 of `C.mkAdd`". An unrelated lambda added in `C` makes them 1 and 2.
**Cure.** The names are only used when there is exactly *one*. So write "unknown" as soon as there are two (one existing setting), and number a lambda by the call it belongs to, not by a count over the function.
**Result.** Code gets smaller, 66,796 to 66,455 functions, because copies existed only for their names. 134 of 1,148 argument-count hints are lost.
**Left.** When one lambda arrives, its name still contains the function it is in. That is R35.

### R40 and R41: storing a lambda in a constructor
After translation, two passes copied what one user stores in `Wrap` to every other user of `Wrap`. One of them looked only at the bare name, so two unrelated types with a `Wrap` were mixed (R41).
**Cure.** A constructor only stores its arguments and never calls them, so it needs no such note. Both passes go. 66,796 to 65,782 functions, and a few more calls become direct.

### R50: unknown calls with n arguments
An unknown call with two arguments jumps to a ready-made "two more arguments" entry, which was made only if some call in the program needed it. **Cure:** make the entries for 1 to 8 arguments always, except those a lambda has already received. Code +0.48 %.

### R76: neighbours in a list
In `[ B.f, C.f, D.f ]` every element has the type "one of these three", and `C.f` was compiled under that name. **Cure:** when `C.f` is asked for, write "this is `C.f`". The list keeps its own note.

## 5. First by name, or numbered

- **R51, the first type variable.** Number 0 means both "the first variable of the program" and "any boxed value". If the first one is a `number`, boxed values are treated as numbers. **Cure:** reserve −1 for the second meaning. Output identical.
  Port programs with an unused `aa : number -> number`: 9 of 24 pass today, 24 of 24 with the cure.
- **R52, the first wrapper of a kernel function.** A loop needs the name of a function to call. For `Char.toUpper` the compiler searched the program for any function that only calls it, and took the first by name. **Cure:** call the kernel directly, or make a wrapper named after the kernel. Text +0.2 %.
- **R53, shared constants.** A list such as `[ 1, 2, 3 ]` in a function is built once and shared across the program under a name made from its content. Two that look alike but do not compare equal got `_0` and `_1`; all lived in four pools; more than 8,192 crashed the build.
  **Cure:** the name is the module and the content, and the constant lives in that module. 297 constants become 341. No number, no pool, no limit.
- **R57, `Debug` values.** One counter ran through the whole program. **Cure:** start at 0 in each definition.

## 6. First of its kind

- **R55, `==` on functions.** One bit, "comparing values never starts a garbage collection", was set only if the program happened to declare a helper, and was stamped on every unit. The answer is always yes. **Cure:** a constant. 24 of 24 objects rebuilt becomes 1 of 24.
- **R56, `++` on lists.** The shared helper lived with its only caller, and moved when there was a second. **Cure:** its own unit.
- **R77, a folded `case`.** The pass threw away all its other work if it had folded nothing in the whole program. **Cure:** remove that condition. Output identical.

## 7. All cures together

One compiler was built with all front-end cures, and one back end with all back-end cures.

The front-end patches merged with one small conflict (two patches added fields at the same place).

**Correctness.**
- 764 test programs, run with the cured back end: no output differs, and the same 18 fail their check as with today's compiler (a fault of the test script).
- 25 cases: warm equals clean in all. In 24 no unrelated module changes; what can still change is the unit that holds a copy made *for* the edited module (R34). In the 25th (`rename`) another module still changes, through R35.
- Compilers built from the same source, with and without the cures, were run on the whole compiler 15 times. **All 15 outputs are byte for byte the same.**

**Speed of the program that is produced.** Clean compile of the compiler, five compilers in turn, three rounds, quiet machine (i5-12600H):

| Built with | Elapsed, mean of 3 | Processor time | Program code |
|---|---|---|---|
| today | 80.1 s | 115.7 s | 96.1 MB |
| back-end cures | 79.7 s (-0.5 %) | -0.8 % | 97.1 MB |
| front-end cures | 79.1 s (-1.2 %) | -3.2 % | 95.8 MB |
| **all** | **79.0 s (-1.3 %)** | **-2.7 %** | **96.7 MB (+0.7 %)** |
| R45 alone | 80.8 s (+0.9 %) | +0.2 % | |

Runs of one compiler differ by up to 3 s (the first round was slowest for nearly all), so differences of about 1 % in elapsed time are noise. The extra calls of R45, the main worry, do not show.
These builds leave out R49's one unit per function, which exists only in `eco run`.

**Start-up of `eco run`** (R49), with all back-end cures:

| | today | all cures |
|---|---|---|
| 13 small programs, first run / later runs | 40 / 18 ms | 43 / 20 ms |
| the whole compiler, `--version`, first run / later runs | 11.1 / 1.63 s | 11.2 / 1.69 s |

**Speed of compiling.** The cured compiler also does different work and writes different code. A clean compile of the compiler takes it 77.7 s, against 78.8 s today (-1.4 %); processor time -0.8 % (three rounds in turn). This compares the prototypes, with their test code in them.

## 8. Bugs found in today's compiler

All are valid Elm, right in stock Elm, and were reproduced for this document. None is caught by the 764 test programs, so each needs a test of its own.

| | Program | Today | Fixed by |
|---|---|---|---|
| **B1** | `h :: t -> let rest = f t in h :: (if .. then rest else [])`, and loops with an accumulator | **wrong list**: `[12,11,..,1]` for `[1,2,3,4,5]` | about 10 lines in `EcoListTemplate.cpp` |
| **B2** | an unused `number` function, first by name, in a program with ports | **crash** at run time | R51 |
| **B3** | `let r = Nothing in loop (n - 1) r` | **`Nothing` becomes `Just ""`** | the missing meets, with R28 |
| **B4** | a `Maybe` passed around in a recursive polymorphic function | **garbage text** | R29, unknown types |
| **B5** | a function on `{ a \| payload : Int }` with a local recursive helper | **reads the wrong field** | **not fixed**, cause unknown |
| **B6** | `let r = { a = Nothing, n = k } in ( s r, i r )`, used at two types | the compiler crashes | R29, `let` values (`r` is then computed twice) |
| **B7** | `power : number -> Int -> number` with a `let`, at `Float` | the compiler crashes | R29, unknown types |
| **B8** | `succeed a = let v = State (\s -> ( a, s )) in v`, `Int` state | aborts at run time | R29, `let` values |

## 9. Suggested order

1. **The bugs:** B1 on its own, then R51 with a port test. Find the cause of B5.
2. **Free:** R38, R46, R54, R77, R57, R31. Output is unchanged, or changes only where the relation shows.
3. **Small, and better or equal:** R40 with R41, R19, R76, R37 (b), R53, R52, R48, R55, R56, R47 (with B1).
4. **Storage:** the missing meets with R28 (fixes B3), R27, ports with their C++ fix, unknown types (fixes B4, B6, B7, B8).
5. **With a price:** R37 (a), R45, R49, R50 and the partial cure of R42. Together they cost no measurable speed in the compiler. Other programs may use these fast forms more, so try them on the benchmarks first.
6. **Projects of their own:** the kernels of R29, a full cure for R42, and the names left by R19 (R34 and R35).

R48 and R55 rely on the garbage-collection fix that arrived in `EcoBackend.cpp` on 2026-12-27.

## 10. What was not checked

- The compiler's unit tests (`elm-tests`), the full E2E target, the C++ unit tests, the JVM back end, macOS and Windows. Several unit tests must change with the cures, because signatures or pinned output change.
- Invariants that need new text: MONO_017, MONO_031 to 033, MONO_035, LSS_010, REP_CONSTANT_003, HEAP_085, CGEN_098, CGEN_106, and the bit named in CGEN_072. R42 needs a new one.
- The cases prove that a given edit no longer reaches the other module. They do not prove that no other edit does. **One lesson:** a storage cure passed all 764 programs and was wrong. A check that fails when two views of one value differ would be worth more than another patch.
- The prototypes contain test switches and statistics. They show that the cures work; they are not ready to merge.

## 11. What was built (2026-12-28)

All cures of section 1 are in the compiler, written anew and not taken over from the patches. R29 and R42 are cured in part, as planned. R36 and R44 have tests only.

**The gate.** `cmake --build build --target relations` builds each of 31 small programs, edits one module, and fails if an unrelated module is generated again (or, for the back end, if an unrelated object gets another key). All 31 pass. The `rename` case (R35) is not among them, because it is not cured.

### Where it differs from the text above
- **R27.** The word for `Nothing` depends on how deeply the type is nested: spare word 1023 minus the depth. A `Nothing` constructor that is declared first is marked in the type table, which got one more column.
- **R49.** In `eco run` every function is a unit of its own by default (`ECO_JIT_UNIT_MAX_OPS` is 0). The grouping code stays for measurements. The generous inlining limit for a function with one caller is gone.
- **R42.** A direct call names the copy at the lambda's home only if the home's type has no function in it. All copies must hold the same captured values in the same order; if not, the call stays general.
- **R19.** A call that can reach two or more functions no longer gets an argument-count hint, as predicted.
- **A new check** runs over the compiler's own data and fails when one value is seen in two forms (`ECO_VALIDATE_REPR=1`; MONO_052). It found bug B9.

### Bugs
B1 to B8 are fixed, B5 too. Each has a test that agrees with stock Elm.
- **B9 (new, fixed).** `let ( get, set ) = ( .a, \x m -> { m | a = x } ) in ..` crashed or read the wrong field, because the type of `get` was closed before its uses were looked at.
- **Open.** The same `get` used at two record types still crashes, as before. Fixed by the follow-up (section 12).

### What it costs
Clean compile of the compiler, quiet machine (i5-12600H), three rounds in turn. All but the last row are built from the same, old source and give the same output, byte for byte.

| Built with | Elapsed, mean of 3 | Processor time | Program code |
|---|---|---|---|
| old compiler | 80.2 s | 116.6 s | 96.1 MB |
| stages 1 to 4 | 77.0 s (-4.0 %) | -5.2 % | 94.4 MB |
| + R37 (a) | 77.3 s (-3.6 %) | -4.7 % | 94.7 MB |
| + R45 | 77.9 s (-2.8 %) | -4.6 % | 95.5 MB |
| + R50 | 77.5 s (-3.4 %) | -5.0 % | 96.5 MB |
| **+ R42: everything** | **77.4 s (-3.5 %)** | **-5.1 %** | **96.7 MB (+0.7 %)** |
| the new compiler, built by itself | 76.1 s (-5.1 %) | -5.9 % | 96.8 MB |

Runs of one new compiler differ by up to 0.7 s, and of the old one by 3 s. So the gain is real, and the stage 5 cures together cost about 0.4 s. Of the single ones only R45 (+0.6 s) is near what can be seen.

Fast calls through function values that were lost, in the compiler itself: R37 (a) 1,997 partial applications, R42 381 of about 33,800 lambda calls. The generated code (MLIR) grew from 140.2 to 145.4 MB.

| Start-up of `eco run` | old | new |
|---|---|---|
| 13 small programs, first run / later runs | 63 / 41 ms | 61 / 43 ms |
| the whole compiler, `--version`, first run / later runs | 11.2 / 1.70 s | 11.6 / 1.74 s |

### Not checked
macOS and Windows. Other programs than the compiler were run for their output, not timed.

## 12. The follow-up (2026-12-28, `plans/spooky-relation-cures-followup.md`)

**R29 and R42 are cured in full, and with them all of the 27 that need a cure.** Also cured, although they follow the imports: R35, R43, and the part of R34 that concerns functions made for a lambda. The gate has 57 cases; `rename` is among them now.

- **R29, lost types.** The typed graph gives each use of a local its own type, and the monomorphizer makes a copy of a local value for each type it is used at, also through a destructured `let` and in a group of local functions that call one another. No value reaches a place that does not know its type: 0 cases in the compiler, 1,849 test programs and 1,011 random ones. The ordinary form is therefore no fallback any more, and a value with two forms stops the compile (MONO_052).
- **R29, kernels.** The C++ kernels build and read `Maybe` in the short form (`runtime/src/allocator/KernelMaybe.hpp`, MONO_053). Whether a type keeps the ordinary form follows from the type alone, not from the kernels that a program uses (MONO_032). A kernel or an effect manager without an entry in the tables fails the build of the compiler.
- **R42.** `MonoOpt/LambdaHome.elm`. Where a lambda has no home by its own type, a specialization `<definition>_std` is made for it, named from its key (LSS_047). A lambda with a function among its own parameters or in its result gets none, and neither does one that two copies of a local function share.
- **R35, R43.** A lambda's symbol is a hash of its place, the captured values are counted and not named, and the name of a version says how its type differs from the declared one (NAME_001).
- **R34.** A version made for a lambda is stored with the module of the lambda, if that module imports the function's module. In the compiler's build, versions with a lambda in their type that are called only from other modules fell from 4,066 to 270, of about 9,000.
- **Bootstrap.** Stage 5 runs the solver engine without lambda sets, no longer the substitution engine. That one loses types, so its programs keep the ordinary forms, and native code refuses them.
- **Limits.** A local function that calls itself at ever larger types is a compile error; stock Elm accepts it. `repr.nullableMaybe` off is for the JVM only.
- **Price in the compiler itself.** 27,482 of 27,942 fast lambda calls are left (-1.6 %), and there are 1.9 % more functions.
- **Speed: hardly measured.** Clean compiles of the same source by the compiler from before the follow-up and by the final one, in turn, stopped after two rounds: 90.2 and 89.5 s before, 89.7 and 89.1 s after. That shows no large loss and no more. The speed of other programs (`examples/benchmarks`) was not measured, neither for the follow-up nor for R45.

Found on the way: `Random.generate` did nothing at all, natively and on the JVM, and gave no message. It works now, and a program that uses an effect manager without native support stops with an error.
