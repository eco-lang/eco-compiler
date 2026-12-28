# Track e: workers, kernel forwarders, hoisted constants (R45, R46, R52, R53)

MEASURED = I ran it. READ = from the code only. ESTIMATE = neither. No speed was measured.
Source paths are under `/work/compiler/src/Compiler`. The patches are `/tmp/fix/v/e-*/changes.patch`.

| row | cure in one line | tried? result | what it costs | what is left |
|---|---|---|---|---|
| R45 | A function gets its workers because of its own body, never because somebody wants them. It may have both. | Yes. Both cases gone; 764 test programs the same | Output text +3.0 %. 3,086 workers that only their own shim calls, or nobody (197 before). Calls through a shim 1,809 -> 6,369 | none in the cases |
| R46 | A function may have `$hashed` beside the other workers. | Yes. Proved first, then gone; hash tests the same | Nothing in the compiler's own code | The first to hash a result adds a function to G's unit |
| R52 | No search. Call the kernel, or a forwarder named after the kernel and the layout. | Yes. Gone; 764 the same | +701 tiny functions, 625 old ones now unused; +0.2 % text | A pool unit gains the forwarder; an instance made for a function is still named by it |
| R53 | Name = module + content; made in that module's unit. | Yes. Gone; 764 the same | 297 -> 341 constants, +0.03 % text | none found |

All four together are in `e-all` (last section).

Words used here. *X, Z*: two modules that do not import each other. *Worker*: a second version of a
function that takes or returns the parts of a small object instead of the object. *Shim*: what is
left of the plain function then: it only calls the worker and packs or unpacks the object.

## R45. A `let` in Z makes X allocate more

**Example.** F has `f : ( Int, Int ) -> Int -> ( Int, Int )`. X stores `F.f ( n, 1 ) 4` in a list. X has
the two parts of the argument in hand, so it calls `F.f$psplit n 1 4`, which takes the parts. No
argument tuple is allocated. Now somebody edits Z: `let ( p, q ) = F.f ( n, 9 ) 3 in p * q`. Z would like
the *result* in parts, so `f` gets the worker `F.f$sret`. The compiler gives a function only one kind
of worker, and `$sret` wins. `F.f$psplit` is gone, and X allocates the argument tuple again.

**What it is for.** Fewer small objects. In the compiler's own code 1,245 functions have `$sret` and 70
have `$psplit` (MEASURED). An older plan recorded a clear gain from `$sret`
(`/work/plans/opt-tier1-aggregate-promotion.md:605`; READ, not measured again).

**The spooky questions.** There are three.
1. "Does anybody in the program take a result of f apart in a `let`?"
   `GenerateMlir/StructReturn.elm:334-357` (`letCalled`).
2. "Does anybody in the program pass f an argument that is in parts?"
   `GenerateMlir/ParamSplit.elm:570-598` (`justified`).
3. "Does f already have `$sret`?" then no `$psplit` (`ParamSplit.elm:491`). This passes the answer
   to question 1 on to people who only care about question 2.

**Cure.** Decide from f's own body and the functions f calls. Built as `e-r45b`:
- `StructReturn.promoted`: delete `letCalled`. Every function whose result positions all build the
  tuple (or one-constructor value) gets `$sret`.
- `ParamSplit.promoted` / `onePass`: delete `justified` and the exclusion of `$sret` functions. Every
  function whose body only reads the parts of a parameter gets `$psplit`.
- `Functions.generateClosureFunc`: a function may have both. The body is then written twice, once per
  worker; the plain function is the shim of `$sret`.
- `Expr.tryPsplitCall`: more parameters are split now, so a call may have only one of two split
  arguments in parts. Before, that call fell back to the shim. Now it reads the parts of the other
  argument from its object and still calls the worker.

The two fixpoints stay. They only carry facts from a callee to its caller, which is allowed.

**Tried?** Yes (MEASURED).
- `psplit_lost2`: before, the edit of Z redid F, X and Z, and X got worse code. After: only Z.
- `psplit_gained` (`/tmp/rel/codegen/cases2.py`): before F, H, X and Z. After: only Z.
- Warm equals clean in both. The programs print the same as with the unchanged compiler (`psplit_gained`
  only for the inputs 0, 1 and 2, because it is exponential in its input).
- All 764 test programs: same output, the same 18 CHECK lines fail as before.
- The compiler's own code (MEASURED; `e/cnt.py`, `e/both.py`):

| | before | after |
|---|---|---|
| functions / text | 66,796 / 142.29 MB | 70,655 / 146.55 MB (+3.0 %) |
| `$sret` workers | 1,245 | 3,003 |
| `$psplit` workers | 70 | 2,160 |
| functions with both | 0 | 510 (their `$psplit` copies: 1.06 MB of text) |
| workers called by nobody but their shim, or by nobody | 197 | 3,086 |
| places that call a worker directly | 4,054 | 7,006 |
| places that call a shim | 1,809 | 6,369 |

  No function disappears. Following the calls from the entry points (my own script, not the back
  end), 119.2 MB of text is used before and 122.1 MB after (+2.4 %).
- I linked the compiler built this way (`/tmp/fix/e/eco45`, ready for a speed measurement; compare it with
  `/tmp/ic/bin/eco-cur`). Program file: 140.8 -> 141.9 MB (+0.7 %). It then compiled the compiler's own
  source: the output is the same byte for byte as `/tmp/ic/base/cold.mlir`. It made 386.0 million objects,
  where the unchanged compiler made 389.0 million (-0.8 %; counted, not timed; the two
  runs used different package caches, `ECO_HOME`). The likely reason: more calls can pass parts.

**Are unused workers dear?** Less than one would think, because a first worker is not a copy.
- One worker: the body *moves* into it, and the plain function becomes a shim. If nobody calls the
  worker directly, the price is the shim and one more call. The back end cannot drop such a worker,
  because the shim calls it (READ, `Passes/EcoReachability.cpp`: it keeps all that can be reached).
- A second worker (`$psplit` beside `$sret`) *is* a copy of the body. If nobody calls it, nothing
  refers to it, and that same pass erases it. So it costs front-end output, not program size
  (READ; the small growth of the program file fits this).
- The pass sees the linked program, so no function's text depends on what it drops.

**Alternatives.**
- Give both workers but keep "only if somebody wants it": X would be right, but F still changes when Z
  is edited. Half a cure.
- A unit of its own per worker: not needed for `$psplit`, and does not help for `$sret` (the shim still
  has to know).
- **Try this next if the hops cost speed:** let the plain function keep its own body instead of being a
  shim. Then nobody pays a hop, and every version that nobody uses is dropped by the back end. Every
  choice still comes from the function alone. Price (ESTIMATE from the text sizes): the front end writes
  14.8 MB more; 410 functions are used both ways and stay twice, 1.9 MB. Not built.
- No worker for tiny functions: a rule about the function's own size is not spooky either. It would remove
  about half of the useless ones. Not built.
- One worker that takes *and* returns parts. Better code for a caller that has both, and no copied
  body. It needs changes at each place that calls `$sret`. Not built. A good second step.

**Risk.**
- *More hops.* This is the real price. 2,637 of the 4,653 functions with a worker are only ever called
  the plain way, so each call takes one more step. 1,489 of those are tiny (under 15 lines of MLIR,
  such as `Tuple.first`). LLVM may inline some; I did not look. Speed must be measured for this row.
- *Deep recursion.* Two functions that call each other and return tuples get workers now. I ran such
  a pair 600,000 deep with both compilers: fine. Both run out of stack at 900,000 (MEASURED). I saw no sign that the cure makes it worse.
- *Invariants.* CGEN_064/067/088 describe how a worker is lowered, not who gets one. CGEN_119
  (decide from facts) still holds, with fewer facts. The text "at least one let-bound call" must go
  from the docs.
- The JVM back end has `$sret` switched off. I did not test it.

## R46. A `$hashed` worker comes and goes

**Example.** G has `g : ( Int, Int ) -> Int -> P` that builds a `P`. X writes `Hash.hashed (G.g pr n)`. The
compiler makes `G.g$hashed`, a copy of `g` that builds the `P` with room for its hash, and X calls it.
Otherwise X would build a `P` and then have it copied by the runtime (`Eco_Kernel_FNV_hashed`).

**Proved.** Yes, with a small program (`/tmp/fix/e/cases46.py`; MEASURED). Two things happen.
- `hashed_lost`: Z starts to take a result of `G.g` apart. `g` gets `$sret`, and a function with `$sret`
  or `$psplit` may not have `$hashed`. So `G.g$hashed` disappears, and X, not edited, goes back to the
  slow way. This is the bad one.
- `hashed_first`: X is the first to hash a result of `G.g`. Then G's unit gets one more function. X and
  G change; no third module does. (Z's unit was made again, but came out identical.)

**The spooky questions.** "Does g have another worker?" (`GenerateMlir/Backend.elm:2321-2325`), whose
answer came from strangers. And "does anybody hash g's result?" (`HashedSpine.elm`, `promote`).

**Cure.** Drop the exclusion: pass `\_ -> False` (built as `e-r46`, one line). The three workers are
written independently, so nothing else is needed. Together with R45's cure, X's code then depends only
on g's body and what g calls.

**Tried?** Yes (MEASURED).
- `hashed_lost`: X's fragment is now identical before and after. `g` has `$sret` and `$hashed` at once.
- The 31 hash and SeqDict tests of `test/eco-system`: same output, same set of `$hashed`
  functions, no new CHECK failure (one fails with the unchanged compiler too).
- One in four of the test programs (191) with this change alone: output *and* MLIR the same.
- The compiler's own code has no `$hashed` worker at all. Its output is the same, all 66,796 functions.

**What is left.** "The first one who hashes makes the worker" is the same thing as "the first one who
uses a generic function at a new type makes the instance". Only G's unit grows. If that is unwanted:
put each `$hashed` worker in the unit of the module that asks for it, under a local name. Not built.

**Alternative: always make it.** Too much. In the compiler, 12,835 functions return one boxed value and
build a custom value somewhere in the body (MEASURED, by a text search). They hold 41 of 142 MB of output.
That is an upper bound for what would be copied. The back end would drop the unused ones, but the front
end would have to write them.

**Risk.** Low. CGEN_098 says "not in sretPromoted or psplitPromoted" and must be changed. A
function can now have four versions (plain, `$sret`, `$psplit`, `$hashed`).

## R52. Everybody calls the first function that only forwards to a kernel function

**Example.** `Mid.conv` does `String.map Char.toUpper s`. The loop needs the *name* of a function to
call. `Char.toUpper` is only a wrapper of the kernel function `Elm_Kernel_Char_toUpper`, and inlining has
removed the wrapper. So the compiler looks for any function in the program that does nothing but call
that kernel function. If there are several it takes the first by name. Now somebody writes
`AaUp.up c = Char.toUpper c`. `AaUp` is before `Char`, so `Mid.conv` now calls `AaUp.up`.

**What it is for.** Without a function's name the loop would have to call through a closure for every
element. The step is used a lot: 749 functions of the compiler use it for `::` (as in
`List.foldl (::)`), some 20 for others (MEASURED).

**The spooky question.** "Which function in the whole program is the first that only forwards to
kernel k?" `MonoOpt/AbiCloning.elm:1161` (`kernelForwarders`), used at 1997 (`forwarderAt`) and about 3466.

**Cure.** Do not search. Built as `e-r52`:
- A direct call calls the kernel function itself. No forwarder is needed.
- A loop that needs a name gets a forwarder that the compiler makes. Its name is the kernel's name
  and a hash of the layout: `Elm_Kernel_Char_toUpper_$_1859999261709853`. All who need it make the
  same one. It lives in the pool for `elm/kernel`, not in a user's module.

Several modules may ask for the same forwarder. It is the same text whoever asks, and the text of the
one who asks never depends on who else did.

**Tried?** Yes (MEASURED).
- `rs-forwarder`: before, an edit of AaUp redid AaUp, Mid and List. After: AaUp and List. List is
  right: its `List.map` instance is the one made for `AaUp.up`, so it is named by it (R34's kind).
- All 764 test programs: same output, the same 18 CHECK failures.
- The compiler's own code: 701 new forwarders, 695 of them for `::` at different types. 625 old
  `List.cons` functions are now called by nobody. No other function appears or disappears. Text 142.29
  to 142.63 MB (+0.2 %). After dropping the unused ones: 76 small functions and 0.04 MB more.

**Cost.** About that. The 701 have only 56 different bodies. Naming a forwarder by its machine types
and its text would save most of them. Not built.

**Alternatives.**
- "Call your own callee": there is none. After inlining, `Mid` no longer names `Char.toUpper`. One could
  keep the name through inlining; that is a change in many places.
- Do not inline wrappers of kernel functions when used as a value: the same, and `Basics.add` and
  friends would lose their direct form.

**Risk.**
- The layout is written by `layoutString` (AbiCloning.elm:456). Its doc says two different record
  types can give one string. A forwarder treats a record as a pointer, so I expect no harm, but a
  real change should use `StableNames.typeDescSymbol (typeKeyPair ..)`, as R53 does. One line. Not built.
- A kernel function applied to fewer arguments than it takes is refused (`peelKernel`).
- The pool unit gets one more member when somebody is the first to need a kernel function in a loop.
  Nobody else's code changes. What to do about pools in general belongs to the rows on pools.
- Left over: the whole pass is skipped when a program has no function values at all
  (`abiCloningPass`). READ; I have no example where it shows.

## R53. Hoisted constants: ranks, shared pools, a limit

**Example.** Zed has `[ 1, 2, 3 ]` in a function. It is built once, in a function of its own
`CafHoist_hoist_$_266..`, and shared. Aaa gets the same list, at a type that still has an open
variable. The two have equal content, but they are not `==` for the compiler. So they are kept apart and
get numbers: `.._0` and `.._1`. The numbers go by name, Aaa first. So Zed's constant is renamed, and
Zed's code with it.

**What it is for.** Without it, constant data would be built again on each call.

**The spooky questions.**
1. "Is there another constant with my content, and which number am I?" `MonoOpt/CafHoist.elm:621-669`.
2. "Who else is in my pool unit?" There are four pool units for all constants (`GenerateMlir/Units.elm:145`).
3. "Are there more than 8,192?" (`CafHoist.elm:454`). Then the build *crashes* (`Pipeline/Steps.elm:1109`).

**Cure** (the favoured one; built as `e-r53`). Name = module + hash of the content:
`Zed_hoist_$_<hash>`. The constant is made in that module's own unit.
- `CafHoist.mergeNode`: look a constant up by its name; the same name means the same constant. If the
  content is different, crash (as for all names, NAME_001). No numbers. No limit for constant data: a
  constant that is not hoisted is written in place, so hoisting never makes the program grow without end.
- The hash has the package, the type and the content. The type is written in full with
  `StableNames.typeDescSymbol (typeKeyPair ty)`. The old key used `toComparableLayoutType`, which can
  write two record types alike.
- `Units.plan`: the constants do not count when the number of units of a module is decided.

**Who owns a constant that inlining brought in?** The module of the function that contains it
afterwards. Case `inl_const` (`/tmp/fix/e/cases53.py`): `K.small` has a list and is copied into X and Y.
There are then `X_hoist_$_216..` and `Y_hoist_$_216..`. If Y stops using it, only Y changes. If K's list
changes, X and Y change, and both import K. (MEASURED)

**Tried?** Yes (MEASURED). Units redone, before and after:

| case | before | after |
|---|---|---|
| `rs-hoist` | Aaa, **Zed**, two pool units | Aaa |
| `hoist_share` | Y, two pool units | Y |
| `inl_const2` (K edited) | X, Y, one pool unit | X, Y |
| `budget` (limit set to 2) | the build crashes | builds, only Y |

- `[ 0.0, 1.0 ]` and `[ -0.0, 1.0 ]` in one program: right result. `-0.0` is a call of `negate`, so it is
  not constant data and is not hoisted.
- All 764 test programs: same output, the same 18 CHECK failures.
- The compiler's own code: 297 -> 341 constants, no numbers left, text 142.29 -> 142.33 MB. I replaced each
  constant's name by its body in both outputs: then all 66,499 other functions are *identical*. So in
  this program the new key joins no two constants that differ, and only names changed.

**The smaller cure** (keep the pools, only let equal content be one constant). It removes the numbers.
It does not remove questions 2 and 3: a new constant in Y still changes a pool unit that has X's
constants in it. Not built. The favoured cure has about 110 new lines, and is simpler afterwards.

**Risk.**
- FORBID_OPT_003 (no sharing of a slot without proof of equal layout): the full type is in the key.
- HEAP_035/036 (the slots of constants): not touched. There are a few more slots.
- Full hoisting (off by default) keeps its old naming by owner, and its limit.
- A key like `List.cons`'s symbol inside the content is itself a stable name (READ).

## All four together: `e-all`

- The cases of the four rows again, except `budget`: warm equals clean, and only the units named above are redone.
  `hashed_lost` is better than with R46 alone: now G and X are not even made again, only Z (and `List`,
  which gets a new instance). MEASURED.
- The case programs print the same as with the unchanged compiler. All 764 test programs: same output, the
  same 18 CHECK failures. The hash tests: same output, same `$hashed` functions.
- The 179 programs of `test/eco-elm`: the same 9 CHECK failures. Three outputs differ only in crash
  addresses and progress lines (one of them is a test that is expected not to compile; it still does not).
- The compiler's own code: 66,796 -> 71,400 functions, 142.29 -> 146.93 MB of text (+3.3 %). Nearly all of
  it is R45.

**Not checked.** Speed. The elm-test suite: some of its tests must change (READ):
`WorkerFactsTest.elm:50` ("two workers that only justify each other are not made"),
`CafHoistTest.elm:583-593` and `UnitsTest.elm:60` (the name `CafHoist_hoist_$_`, the pool). The JVM back end. Full hoisting (`cafMemo.hoist.enabled`).
The other test folders, except `eco-elm` and the hash and SeqDict tests of `eco-system`.

The scripts in `/tmp/fix/e` (`cnt.py`, `both.py`, `an53.py`, ..) read `.pkl` files that I deleted to save disk
space. `syms.py FILE.mlir OUT.pkl` makes them again, from `/tmp/ic/base/cold.mlir` and `v/e-*/self.mlir`.
