# 14: Every relation between two compilation units, and which can be made stable

**Status:** research, 2026-12-27. **All 27 relations that need no import path are cured in the compiler since 2026-12-28, but for R36 and R44, which need no cure** (`15-curing-spooky-relations.md`, sections 11 and 12). The cured ones are R19, R27 to R29, R31, R37, R38, R40 to R42, R45 to R57, R76 and R77. Of those with an import path, R35 and R43 are cured and R34 is cured for its neighbours; what is left of them is in the table. This text describes the compiler before that; where the two differ, 15 is later. The other relations are unchanged. It replaces the catalogue in `08-dependency-relation.md` section 5, which predates
stable names, and it is meant to be settled before the engine of `13-forward-delta-global-phase.md`: fewer relations make that engine smaller.

**Marks:** **P** proved by building a small program before and after an edit. **R** read in the source. **M** measured on the compiler's own source.
**Evidence:** `experiments/x15-unit-relations/`: seven reports, the test programs and the scripts. Every row names the report rows behind it
(`FE` front end, `MO` monomorphization, `OP` optimisation, `CG` code generation, `BE` back end, `HU` random edits).

## 1. The answer in short

1. **There are 77 relations** (section 4). Calling a function is one of them. In several, X and Y share no import path at all.
2. **13 are needed** by the language or by correct code. **21 are trades**: X's code really differs, because of an optimisation that looks at the whole program. **42 are avoidable**, wholly or in part.
   One is a bug that produces wrong code (section 6).
3. **Both of your examples are right.** Code that only passes a value around does not need to know its shape. When a custom type changes, such code is generated again and comes out byte-identical.
   When a record changes, it differs only in hashes inside names, and in an annotation that nothing reads.
4. **The largest avoidable cause is names that say too much.** A function's name includes the full type it is used at, with all record fields. In the worst edit measured, 2,392 functions of the compiler changed,
   and 17 really differ.
5. **Most avoidable relations need no new theory:** hash only what is read, never elect "the first by name", and never ask "does anyone, anywhere" for a fact that a declaration can settle.
6. **Correctness of today's incremental build held everywhere:** in 2,480 random edits, a warm build never differed from a clean one.

## 2. Two words that matter

**What is redone.** *Compile*: a module is compiled from source. *Translate*: a specialization (a function at one type) is translated again.
*Generate*: an output unit, usually one module's functions, is generated again. *Lower*: the back end makes machine code again.

**Whether it is needed.**
- **Needed:** the correct code of X really differs, or the language demands it.
- **Trade:** X differs because of a whole-program optimisation. It can be cut, at a price in speed or size.
- **Avoidable:** X's code would be the same but for a name, a number, an order, a grouping, or a check that looks at too much.

"No path" means that neither module imports the other, directly or through others.

## 3. Your two examples

### 3.1 Changing the shape of a type

T defines a type. *Look* takes values apart. *Pass*, *Wrap*, *Eq* and *Far* only hold, forward or compare them; *Far* does not even import T. (P, 15 edits; M)

| Edit | Redone today | Really different |
|---|---|---|
| Custom type: constructor added, renamed, reordered, given another field; opaque or not | Modules that name its constructors are compiled. **Every unit that holds a value** is generated, *Far* and `List` too | T, the code that takes it apart if its tags or fields moved, and the type's descriptor. **All others are byte-identical** |
| A type *inside* an opaque type changes | Only the inner module, T, and descriptors | the same. This cut-off already works |
| Record: field renamed that nobody reads | Every module that names the record is compiled, and every function that touches it is translated, generated and lowered | **only names**: 18 of 18 changed functions |
| Record: field added, or its type changed | the same | T, code whose field positions moved; in the others names and one unused annotation |
| One-field wrapper gets a second field | Every unit that holds a value | all of them, when the field was an `Int`: it was passed bare and is now a pointer. **Needed**, given that wrappers are erased |

So code that only passes references around can keep working, and in all but the last row its instructions do not change.

**On the compiler itself** one new field in a widely used record (`x12-e4`) generates 138 units with 27,485 functions (M):

| Functions | |
|---|---|
| 25,093 | identical |
| 2,373 | same code, other hashes inside names |
| 2 | the same, and the unused annotation |
| **17, in 4 units** | really different |

The renaming is consistent: when names are followed through the whole call graph, all 66,796 functions of the two programs pair up one to one.

### 3.2 Numbers and names

Run-wide counters are nearly gone since the stable-names work. What remains is subtler: a name that says *too much*, or that depends on *who else exists*.

| Name | Contains | So it changes when |
|---|---|---|
| Function at a type | the full type, with all record fields | a field is added or renamed (R26) |
| Instance of a generic function | the function that passes it a lambda, the lambda's place and number, the names of captured locals | that caller is renamed or rearranged (R35) |
| Lambda | its position in its owner | a lambda is added before it (R43) |
| Shared constant | its content, and a rank `_0`, `_1` when two look alike | another one appears or goes (R53) |
| Output unit | a hash of the function's name, and the number of functions in the module | the name changes, or the 257th function arrives (R65, R66) |

## 4. The full list

### 4.1 X uses something of Y directly

| | X depends on | Smallest edit, and what it redoes | Needed? | How to make it stable | From |
|---|---|---|---|---|---|
| R1 | the text of its own source | a comment: compile that module only | Avoidable, small | hash without positions; stored positions would then be stale | FE-1, FE-28 P |
| R2 | the type of each value it asks for | the type changes: compile X | **Needed** | already per name: a new export disturbs nobody | FE-2, MO-20 P |
| R3 | the **names of type variables** in that type | `a` renamed to `elem`, even in a private helper: compile importers, translate; same output | Avoidable | number the variables in the hash | FE-3 P |
| R4 | the **names of aliases** in that type | a record written out in place of its alias: as R3 | Avoidable | hash the expanded type; two passes stop at aliases and must be changed with it | FE-4 P |
| R5 | the order of fields in an alias | two fields swapped: compile X | Avoidable unless X uses the record constructor | hash the order only then | FE-6 P |
| R6 | the **whole** declaration of a type, once one constructor is named | constructor added: compile X though it only builds another; a type variable renamed: translate | Needed for `case`, avoidable for code that only builds | record "builds" apart from "matches"; number the variables | FE-7, MO-23 P |
| R7 | exhaustive matching | constructor added: X no longer compiles | **Needed** | - | FE-8 P |
| R8 | arity, kind and calling convention of what it calls | a parameter added | **Needed** | early cut-off exists | MO-21, CG-23, OP-23, BE-13, BE-26 P/R |
| R9 | whether what it names is recursive | a function starts to call itself: translate all that name it | Avoidable, it seems | hash both kinds alike, if translation does not care (not checked) | FE-15 P |
| R10 | the bodies inlined into it, to **any depth** | edit eight modules down: X generated. Also when the body passes a size limit, or joins a call cycle | Trade | inline only within a package: +4.9 % run time (older measurement) | OP-20, OP-21, OP-22 P |
| R11 | constants copied into it | `size = 17` to `18`; or the constant passes 24 nodes | Needed for the value, trade for copying | call it in place of copying | CG-9, CG-9b P |
| R12 | bodies read by encoder fusion and list loops | such a body changes | Trade | do not fuse across functions | CG-22, OP-24 R |
| R13 | its recursion group | a member changes: the group is translated | **Needed** | stays in one module | FE-27, MO-26 P |
| R14 | a callee's package, or a kernel's identity | none by an ordinary edit | **Needed** | - | CG-31, BE-25 R |
| R15 | whether an unused constant is pure | its body stops being pure | Trade | drop the rule | BE-14 R |

### 4.2 A fact reaches X through modules that nobody edited

| | X depends on | Smallest edit, and what it redoes | Needed? | How to make it stable | From |
|---|---|---|---|---|---|
| R16 | the fields of a record it never touches, because aliases are written out | field added: compile every module whose types mention it, at any distance | Avoidable for compiling | keep the alias as a reference with a hash. In source code: wrap the record in an opaque type | FE-5, FE-9 P |
| R17 | the end of a chain of aliases | `B.f = C.g1` becomes `C.g2`: X calls another function | Trade | let the linker resolve the alias. In `x13-e4` 185 of 189 changed functions differ only in this (M) | FE-12 P |
| R18 | whether a callee got extra parameters, which depends on the size of *its* callee | a body passes a limit: translate a third module | Trade | use written arities only; cost unknown | FE-13 P |
| R19 | which functions may come back from a call (its lambda-set signature) | a lambda inserted in `C`: units with **no path** to C | Which ones: trade. How they are named: avoidable | R35's cure; hash only the arrows used | FE-14, MO-07, MO-22, MO-24 P |
| R20 | whether a callee can allocate, and how much | a leaf starts to allocate: lower the callers upwards | Trade, then needed for safety | round the amounts to classes | BE-7, BE-9 P |
| R21 | machine code of small callees, transitively | a constant changes two calls away: lower at -O2 | Trade | import less; the quick tier already does not | BE-10 P |
| R22 | struct returns of the functions whose results a callee returns | such a chain changes | Trade | R45's cure | CG-5 R |

### 4.3 X and Y share a type

| | X depends on | Smallest edit, and what it redoes | Needed? | How to make it stable | From |
|---|---|---|---|---|---|
| R23 | tags, positions and slot kinds, where X builds or takes apart | reorder constructors; add a field | **Needed** | - | CG-12, MO-36 P |
| R24 | the layout of types it **only passes on** | constructor added: generated, identical | **Avoidable** | put the layout in the key only where code reads it | CG-13, OP-2 P |
| R25 | an annotation with the shape of each parameter; the constructor's name on each construction | field added; constructor renamed | **Avoidable: nothing reads either** | remove them. CGEN_065 itself says "consumer-less" | CG-10, CG-11 P |
| R26 | the **full type inside each function's name** | field added or renamed: translate, generate and lower everything that touches the record, and all its callers | **Avoidable** for generating and lowering | bind names late, or leave records out of names (section 5) | CG-1 P, M |
| R27 | whether **anyone** uses `Maybe Shape` | first such use, **no path**: `Shape` loses its compact form in every module | Trade | decide `Shape` from its declaration, and let `Maybe Shape` follow | OP-1 P |
| R28 | whether **any** instance of a wrapper type is awkward (on a cycle, seen by a kernel) | `type T = T (Box T)` anywhere: `Box` is no longer erased at any type | Trade; "all instances" is avoidable | exclude only the awkward instance (soundness to be checked) | OP-3, OP-4, OP-9 P |
| R29 | whether `Maybe String` meets a **port**, or an **open type variable**, anywhere | either one appears, **no path**: every user of `Maybe String` allocates again | Trade | convert at the meeting point. **2026-12-28:** cured. The form follows from the type alone; the C++ kernels take the short form, and no value loses its type | OP-6, HU-03 P |
| R30 | which null words the inner type uses | inner type gets a constructor without fields: users of `Maybe Inner` | Trade | one fixed word per nesting level | OP-7 P |
| R31 | which type of a cycle is first by name | a type that sorts first is added | Avoidable | choose within the cycle | OP-8 P |
| R32 | whether a port's payload is allowed | a function put inside a payload type: build fails | **Needed** | - | FE-24 R |
| R33 | type descriptors in 32 shared pools, the root table of types, JVM layout classes | a type changes: its pool only; users do not change | Content needed, sharing avoidable | already good, since names do not contain the content | CG-20, BE-18, BE-29 P/R |

### 4.4 X and Y use the same generic function, or X *is* that function

| | X depends on | Smallest edit, and what it redoes | Needed? | How to make it stable | From |
|---|---|---|---|---|---|
| R34 | which instances anybody asks for | first use of `List.map` at a type: a `List` unit is generated | Needed for the instance, avoidable for its neighbours | put instances in the unit of the asker, or in small units. **2026-12-28:** a version with a lambda in its type is stored with the lambda's module, if that imports the function's module. A first use at a plain type still adds to the function's module | MO-08, MO-09, CG-17, OP-18, BE-20 P |
| R35 | **the caller's name and layout**: function, `let` path, lambda number, captured names, enclosing type | rename private `B.go`: unit `List` and others, translated and generated | **Avoidable** in part | captures by index; no type when the caller is not generic; number per call. The caller's name stays, unless R34's cure or late names hide it. **2026-12-28:** cured for renamed functions, locals and captures, and for a new `let` around a call. A lambda that is returned and gets a local name still changes the module that uses it | MO-02 to MO-06, MO-37 P |
| R36 | which instances turn out equal, and which one stands for them | a caller comes or goes | Trade; the choice is avoidable | none needed: reversing the choice changed no output (15) | MO-15, MO-16, MO-17 P |
| R37 | there being **exactly one** instance that fits | a second use elsewhere, **no path**: a direct call becomes a slow general call | Trade | name the instance in the lambda set, not only the function | OP-12, OP-19 P |
| R38 | the same, for a direct call that ignores the answer | a second caller: the first one generated, identical | **Avoidable** | leave it out of the key | OP-10 P |
| R39 | limits per function: 50,000 instances, type size, endless recursion | errors only | **Needed** | - | MO-33 R |

### 4.5 X and Y share a function value or a constructor

| | X depends on | Smallest edit, and what it redoes | Needed? | How to make it stable | From |
|---|---|---|---|---|---|
| R40 | every function that anyone stores in the same constructor | a lambda added in `C`: users of the constructor in `B` | Trade | do not narrow across modules: no function differed in an older experiment (X7c) | MO-11, MO-12, MO-13 P |
| R41 | constructors **with the same bare name** in unrelated types | `C` has its own `Wrap`: `B`'s code changes, **no path** | **Avoidable** | use the qualified name; two places | MO-10 P |
| R42 | which copy of a lambda is first by name; whether all copies agree; the number of parameters of all candidates | another copy appears | Choice avoidable, agreement a trade | name the target from the lambda and its layout. **2026-12-28:** cured. A lambda has one home by its own type, a version made for it alone, or no direct call | OP-11, OP-14, OP-15, MO-14 P/R |
| R43 | the number of a lambda in its owner | a lambda added before it: `List.map` in `elm/core` changes | **Avoidable** | late names. A hash of its content would instead change at each edit of its body. **2026-12-28:** a lambda is numbered among those at the same place only: the same argument of the same function, or the same record field | CG-3, CG-24 P |
| R76 | the functions named **before** it in the same list or branches | `[ B.f, C.f, D.f ]`: rename or reorder `B.f`, and `C` and `D` are translated and generated | **Avoidable** | name a function's own entry only from itself. Not tried; a function that passes itself on is the case to check | HU-01 P |
| R44 | recursion through a function value | such a recursion starts | Trade | none needed: no lost fast call could be produced (15) | MO-18, MO-19 R |

### 4.6 A function is shaped by its callers

| | X depends on | Smallest edit, and what it redoes | Needed? | How to make it stable | From |
|---|---|---|---|---|---|
| R45 | whether **any caller** takes a result apart, or passes a fresh tuple | a `let` in Z: F and the unedited X, **no path**, get other code, and X allocates more | Trade | decide from the function alone. Cost: some versions nobody calls | CG-4, CG-6, CG-7, CG-25 P |
| R46 | whether anyone hashes its result directly | first such call | Trade | the same | CG-8 R |
| R47 | whether it is ever used as a **value** | used once as a value: it and all its callers lose a fast form | Trade | keep both forms | BE-6 P |
| R48 | a call of it made with **a wrong argument type** | `\k -> H.mk s k` written as `H.mk s`: all callers of `H.mk` | **Avoidable**, looks like a small defect | load the captured value with its true type (not tried) | BE-2 P |
| R49 | having **one caller** | a second caller: the first is lowered again | Trade | decide from the function's own size and module | BE-4, BE-5 P |
| R50 | the number of arguments in unknown calls anywhere | first call with two arguments: a new entry for X's closure | Trade | make all entries, or fill them at load | BE-11, BE-12 P |

### 4.7 X and Y share nothing but the program

| | X depends on | Smallest edit, and what it redoes | Needed? | How to make it stable | From |
|---|---|---|---|---|---|
| R51 | **the first type variable of the program** | an unused `aa : number -> number`: everything translated, and **wrong code** (section 6) | **A bug** | reserve the number (not tried) | MO-01 P |
| R52 | the first function by name that only calls a given kernel function | `AaUp.up` becomes `Char.toUpper c`: `Mid.conv` calls it | **Avoidable** | make one such function per kernel, named after it | OP-13, CG-26 P |
| R53 | other constants with the same content; the four pools they share; a limit of 8,192 | the same list added elsewhere: name gets `_1` | **Avoidable** | name = module + content, kept in that module | OP-16, OP-17, CG-18, CG-19 P |
| R54 | whether the program has **at least one** erased wrapper | the first one: every unit that mentions a custom type, identical | **Avoidable** | put it in the key only for types it concerns | OP-5, FE-25 P |
| R55 | whether anyone compares **functions** with `==` | the first one: **every** unit lowered again (24 of 24) | **Avoidable** | make the flag constant | BE-1 P |
| R56 | whether anyone else uses `++` on lists | the first one: B lowered | **Avoidable** | never group the helper with a caller | BE-3 P |
| R77 | whether **any** `case` on a known constructor is folded anywhere | the first one, **no path**: byte decoders in other modules change | **Avoidable** | keep the other rewrites of that pass even when nothing was folded (`MonoOpt/KnownCtorCase.elm`, end of `run`) | HU-02 P |
| R57 | the number of `Debug` functions used as values before it | one added: a later edit elsewhere is redone (never in plain `--optimize`) | **Avoidable** | count per definition | FE-17 P |
| R58 | all packages together, and all kernel aliases | an unused package added: facts of all modules worked out again, nothing translated | Avoidable, cheap today | one hash per package and per kernel | FE-19, FE-20, MO-27, MO-28, MO-30 P |
| R59 | one hash over all foreign facts of a module | one changes: the module's facts worked out again | Avoidable, cheap today | one hash per definition | FE-18, MO-29 P |
| R60 | sizes and names of **all** functions, in how `eco make` and the JVM back end group code | `++` in C: 12 of 32 unchanged functions move | Avoidable | group by module. `eco make` reuses no machine code today, so this costs nothing yet. **2026-12-28:** not cured. `eco make` and the JVM back end reuse no machine code, so nothing is lost; `plans/eco-make-reuses-machine-code.md` would have to | BE-21, BE-22, BE-27, BE-28 P/R |
| R61 | `main`, ports, managers, global roots | one added: the small link unit | **Needed** | - | CG-29, MO-35, BE-19 R |
| R62 | the number of globals (data slices) | a power of two is passed: all slices | Avoidable | a fixed number of slices | BE-17 R |
| R63 | what earlier **runs** called (hot code of `eco run`) | other input | Trade | in the key, so safe | BE-23 R |

### 4.8 X and Y are kept or keyed together

| | X depends on | Smallest edit, and what it redoes | Needed? | How to make it stable | From |
|---|---|---|---|---|---|
| R64 | every other function of its output unit | any: in 20 edits 11,453 functions were generated for 567 that changed (M) | **Avoidable** | smaller units; more files and tables | CG-16 P, M |
| R65 | the hash of its own full name, which chooses the unit | R26 and R35 also **move** it: two units change | **Avoidable** | choose the unit without the type | CG-2 P, M |
| R66 | the number of live functions in the module | the 257th: about half of them move. `Compiler.IR.Source` has 252 | **Avoidable** | cut where a hash meets a condition, not by count | CG-15 P |
| R67 | whether the owner of a constant is live | the owner goes: it moves | **Avoidable** | always use the owner's unit | CG-28 R |
| R68 | facts of callees it does not use, bodies it could have copied, names of locals | such a fact changes: generated, identical | **Avoidable** | hash what is used | CG-14, CG-21, CG-27, FE-16 P |
| R69 | in the back end: an allocation figure it does not use, facts of outside names, the digest of the whole input | the figure changes: lowered, identical | **Avoidable** | the same; a key per function | BE-8, BE-15, BE-16, BE-24 P/R |
| R70 | the entry module, and the settings and version of the compiler | another entry: nothing stored is used the first time | Entry avoidable, the rest needed | share stored results between entries | FE-22, MO-32, CG-32 P |

### 4.9 Checks, and things that must *not* exist

| | X depends on | Smallest edit, and what it redoes | Needed? | How to make it stable | From |
|---|---|---|---|---|---|
| R71 | a name being **absent** from an `exposing (..)` import | Y exposes it: X compiled, or ambiguous | Needed for a clash | leave out names X defines itself | FE-10 P |
| R72 | there being no second module of its name | `src/Char.elm` added: build fails | **Needed** | - | FE-11 P |
| R73 | no `Debug` anywhere, used or not | an unused `Debug.todo`: optimized build fails | **Needed** | store it per module | FE-23 P |
| R74 | the bytes of `elm.json` | a newline added: **every** module compiled | **Avoidable** | compare the parsed file | FE-21 P |
| R75 | no two names with one hash; units agreeing on kernels | practically never | **Needed** | report both places | MO-34, CG-30 R |

Rows of the reports that are not relations between two units: FE-26 (all files are read in each build), MO-25 (a function and its own type), MO-31 (how the state file is grouped).

### 4.10 Was anything missed?

After the five readings of the source, a sixth study looked for relations by experiment: 42 small modules in 19 groups that do not import each other, 49 kinds of edit, 2,724 random edits, of which 2,480 built.
- It found **three** relations that no reading had: R76, R77, and the second half of R29. So the list is close to complete, not proved complete.
- 35 % of the edits generated a unit outside the edited modules and their importers, mostly units of packages (R34, R64).
- 7.8 % of the generated units came out byte-identical.

## 5. Making the relations stable

Seven patterns cover nearly all avoidable rows. All keep the rule that a warm build equals a clean one: each is a function of the program, never of what an earlier build did.
**Rejected for that reason:** keeping last build's numbers, unit sizes or decisions "while they still work".

| Pattern | Cures | Cost |
|---|---|---|
| **1. Bind names late.** A unit refers to "import number 7"; a small table beside it says which name that is. A renamed callee then changes the table, not the code | R26, R35, R43, R52, R53, much of R19 | the bundle format, and the back end must bind the names when it links. The largest piece of work, with the largest gain |
| **2. Say less in the name.** | R26, R35 | below |
| **3. Hash only what is read** | R3 to R6, R24, R38, R54, R58, R59, R68, R69, R74 | a key that is too narrow gives wrong code, so each step needs the existing check that compares regenerated units |
| **4. Remove what nobody reads** | R25 | one invariant and some tests |
| **5. No election:** name a thing from what it is, or use its full name | R31, R36, R41, R42, R52, R53, R76, R77 | output changes once |
| **6. Decide from one side:** the function or type declaration alone, not "does anyone, anywhere" | R27, R29, R37, R45 to R47, R49, R50 | some speed or size, mostly **unmeasured** |
| **7. Group by content, not by count or name** | R60, R62, R64 to R67 | uneven or more units |

**Pattern 2, simulated on the compiler's 45,958 functions (M; nothing was built):**

| The name holds the function and | Distinct names | Names shared by functions with *different* code | Of the 1,331 renamed by `x12-e4`, unchanged and unambiguous |
|---|---|---|---|
| the full type (today) | 45,958 | 0 | 0 |
| **the type, with each record written only as "record"** | 43,846 | 73 | **1,314** |
| also other types only as "pointer" | 32,914 | 478 | 1,299 |

The second line removes nearly all renames of a record edit. The 73 names still need something to tell them apart, and that must not be a rank, or R53 comes back. Pattern 1 has no such
problem, so it is the better end point. Pattern 2 is cheaper and also helps before code generation, where pattern 1 does not.

**Neither pattern stops the *translation*** after a record edit, because the type itself is the key there. That would need records to be known by a reference in place of their fields.

**A side finding.** 39 % of the program's 66,796 functions are copies of another one but for names (27 % of the printed code; 1,186 surplus copies of `List.foldl`). Sharing them would make programs smaller
and remove many R34 and R35 effects. Not explored.

### What remains when all of this is done

The needed rows, and the trades one keeps: bodies copied by inlining (R10), layouts where they are read (R23), calling conventions (R8), allocation facts (R20), and lambda-set facts (R19, R40). These flow
from callee to caller, or from a declaration to its readers. That is the direction in which module interfaces already work.

## 6. Bugs found on the way

All three are fixed since 2026-12-28.

**Wrong code from an unrelated definition (R51).**

An **unused** `aa : number -> number`, first by name in the program, makes `PortEchoStringTest` crash with a segmentation fault; without it the test passes (P: both linked and run with the test host, clean builds).
Type variable 0 is both the first variable of the program and the stand-in for "any boxed type" in keys (`IR/Mono.elm:4233`, `Monomorphize/Prune.elm:271`, `PreMono/AssignMVarIds.elm:261`).
When the first variable is a `number`, unrelated boxed types become `Int`, and a `String` is sent through the port as a number. Reserving the number looks like the fix. It was not tried.

**Two local bugs,** not relations. Both programs are right in stock Elm, and right in Eco without the `let` (P; `hunt/bugs3.py`):
- `power : number -> Int -> number` with its recursive body bound by `let`, used at `Float`: the compiler crashes, `cannot coerce i64 to f64`.
- `succeed a = let v = State (\s -> ( a, s )) in v` with an `Int` state: the program aborts, `a boxed Int was created`.

## 7. Suggested order

**First, the bugs** (section 6). They give wrong output or crashes whatever is decided about the rest.

**A. Small, and a build does less at once.** Each stands alone.
- R25 remove the unread annotations. R74 compare `elm.json` after parsing. R38, R54 and R68 hash only what is read.
- R41 qualified constructor names. R77, R55, R56 no program-wide switch. R48 load the captured value with its true type.
- R3, R4, R5 hash types without variable names, alias names and unused field order.

**B. Medium, output changes once.** R53 constants named by module and content. R52 one forwarder per kernel function. R35 shorter lambda names. R76. R65 and R66 choose units without type or count.
Then pattern 2: records in names only as "record".

**C. Large.** Late binding of names (pattern 1), instances kept with their asker (R34), and records known by reference (R16, and the translation left over from R26).

**D. Trades, each to be measured before it is chosen.** R27, R29, R37, R45, R47, R49, R50. The only costs known are from the X3 experiment of 2026-10-06, as extra run time of the compiler: inlining only within a package
4.9 %, call forms decided within a module 2.9 %, all its local rules together 11.9 %. Those numbers argue against making everything local.

Doing A and B before the engine of document 13 pays twice: fewer units change, and fewer kinds of dependency have to be recorded.

## 8. How sure is this

- **Checked twice.** For the claims that matter most I repeated the experiment myself: R3, R19, R26, R27, R35, R37, R38, R41, R45, R51, R55, R76, R77 and both halves of the type study. In R29 only the type-variable half was repeated.
- **No cure has been built.** "Avoidable" means that the output is the same, or differs only in names, in the cases tried. It is not a proof that the cure is easy.
- **Small programs** show that a relation exists, not how often it fires. The figures on the compiler come from 21 edits chosen to be hard, so they do not predict an ordinary day.
- **Rows marked R** were only read. They are mostly in the back end, the JVM back end and the rarer optimisations.
- **Not covered:** user-written effect managers, packages edited in place, machine code in the random edits.
- `eco make` reuses no machine code today, so rows about lowering matter there only once it does. `eco run` does reuse it.
