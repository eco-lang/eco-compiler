# Track b: two modules that use the same function or lambda (R36, R37, R38, R42, R44)

An *instance* is one function compiled for one type. A *function value* is a function that is passed or stored. A *fast call* is a
direct machine call of the code behind a function value; the *general call* goes through the runtime. In each function type the compiler
keeps a list of the functions the value can be. If the list has one entry, a fast call is possible.

Marks: MEASURED = I ran it. READ = from the source. ESTIMATE = a guess. No speed was measured.

| row | cure in one line | tried? result | what it costs | remaining spookiness |
|---|---|---|---|---|
| R36 | No cure needed in the output; keep a check that the merged bodies compile to the same code | the choice was reversed (b-r36): no byte of output changed | nothing | the body kept can still differ in internal notes (4 of 1,051 merges) |
| R37 | (a) Fast call only if the declared type leaves one instance; (b) one instance per parameter type | yes (b-r37, b-spine): gone on 4 cases; (a) alone fails on one | (a) 1,826 of 30,067 fast calls; (b) gains 93 and removes 825 functions | 8 calls in the compiler; an instance deleted as unused |
| R38 | Do not write the fast-call note on calls that never read it | yes (b-r38): gone; output byte-identical | nothing | none for these calls |
| R42 | Always call the copy in the function where the lambda was written | partly (b-r42): gone on the case | 367 fast calls, 654 more functions, +0.5% text | lambdas written in functions that take or return functions keep the old rule: about 70% of the fast calls of lambdas |
| R44 | No cure needed now | not provable as a lost call, 26 small programs | nothing | the "tied" mark itself depends on other callers |

All together (`/tmp/fix/v/b-fin` = R37 a+b, R38, R42), MEASURED:
- Seven cases (`hof2 arity-set papres tie pap2 pap4 rep6i`): in each, the module that should not change is no longer generated.
  Texts: `cases-cur.txt`, `cases-b-fin.txt`. Warm equals clean in all.
- Test programs: 764. 18 fail their CHECK lines, as with the unchanged compiler (a fault of this harness). No program prints anything different.
- The compiler's own code: functions 66,796 -> 66,625; text 142.29 -> 142.03 MB; fast calls 30,067 -> 27,957 (7% fewer);
  63,968 functions are equal up to hashes in names, 2,657 are other.
- Not run: the front-end unit tests (elm-tests) and the bootstrap. Not measured: speed and compile time.

## R36: other callers affect which of several equal instances is kept

**Example.** `Lib.f` is used with two types that differ only in the lists of functions. After solving, both types are the same. One instance
is kept, the other is dropped.

**Why it happens.** `mergeConvergedSpecs` (`Monomorphize/Solver/Monomorphize.elm:1410`) keeps the one whose first type prints least
(`canonicalMergeRemap`, line 1589). Which types exist depends on all callers. Merging avoids double code.

**The spooky question.** "Which other types was this function asked for, before they became the same?"

**Does it matter?** The name comes from the final type, so it is the same whichever is kept (READ). Only the body could differ. MEASURED:
- Compiler: 1,051 merges; in 4 the bodies differ in internal form. Test programs: 242 merges, 4 differ.
- I reversed the choice (`b-r36`, one line). The compiler's own code: 66,796 of 66,796 functions identical.
  Test programs: 0 of 764 MLIR files differ, including the 4 with differing bodies.

So I could not find an effect on the output. I did not check whether the 4 change a cache key, which would generate a function again with the same text.

**Cure.** None for now. Keep `mergeBodiesDiffer` as a counter and add a test that reverses the choice and compares the output.
If a real difference appears: translate the kept instance again from the final type, so that the body depends on the function and that type only.
Choosing "the least body" instead would be no cure: it is still an election among what other modules asked for.

**Risk.** With R37 (b) the number of differing bodies in the compiler rises from 4 to 11. I did not repeat the reversal on top of it. Do that first.

## R37: a second use elsewhere turns a fast call into a slow one

**Example** (case `pap2`). Bas passes `Lib.fst3 n` to `Mid.run`, where `fst3 : a -> Int -> Int` and `n` is an Int. Now Oth uses `Lib.fst3 "x"`.
Mid is not edited and does not import Oth, but its fast call becomes a general call.

**Why it happens.** The list in `Mid.run` says "`fst3` with one argument supplied". It does not say which instance. `papResolve`
(`MonoOpt/AbiCloning.elm:3526`) looks for instances whose other parameters fit. One fits: fast call. Two fit: no fast call. `matchSpec`
(line 3676) does the same for whole functions and constructors.

**The spooky question.** "Is there exactly one instance in the whole program that fits here?"

**Cure (a): the declared type decides.** Make the fast call only if the declaration proves that one instance can fit: every type variable of the supplied
arguments also occurs in the rest of the type, and no supplied argument contains a function.
`add : Int -> Int -> Int` passes. `fst3 : a -> Int -> Int` and `map : (a -> b) -> List a -> List b` do not.
- `buildMemberOrigins` (`Monomorphize.elm:6000`): work this out from the declared type (`prefixIsFixed`), store it as a Bool in `OriginPap`.
- `papResolve`, `matchSpec`: use it, and require that the parameters and result at the call contain no function.

**This alone is not enough.** Case `pap4`: Oth starts to write `if n > 7 then Lib.add else Lib.sub`. This gives `Lib.sub` a second instance with the
same parameters. Only the list on its own arrow differs: "sub" and "add or sub". The fast call in Mid goes away again. The compiler's code has 749
functions-at-a-type with such copies.

**Cure (b): one instance per parameter type.** `stampSpineGo` (`Solver/Translate.elm:4469`) writes the function's own entry on its own arrow, but keeps a list that is
already there. Always write the own entry. The comment above it already says that the arrow "can only hold `g`". 5 lines.

**Not chosen.** Naming the instance in the list: then `go n f = go (n-1) (step f)` can make new entries without end (READ). Picking the least of
several: an election, no cure. Asking for a general instance on purpose: possible, but the solver would have to request it; not tried.

**Tried?** MEASURED:

| | b-r37 (a) | b-spine (b) | unchanged |
|---|---|---|---|
| `papres`, `tie`, `pap2`: Mid generated again | no | not run | yes |
| `pap4`: Mid generated again | yes | no | yes |
| `pap1` (`Lib.add n`) keeps its fast call | yes | not run | yes |
| test programs whose printed output differs | 0 of 764 | 0 of 764 | |
| functions in the compiler's code | 66,796 | 65,971 | 66,796 |
| text, MB | 142.01 | 141.57 | 142.29 |
| fast calls | 28,241 | 30,160 | 30,067 |

**Cost.** (a) loses 1,826 fast calls, 6%, almost all for partly applied functions such as `map f`. An earlier plan found no time gain
from this kind of fast call (plans/lss-pap-fast-stamp.md:846, READ), so the loss may be small. That must be measured. (b) costs nothing I could see.

**Risk.** (b) changes what LSS_010 says: the stored type would no longer be the join of all demands on the function's own arrows. (a) stays within LSS_025.
Tests that build `OriginPap` need the new field.

**What is left.** With (a) and (b), 8 calls in the compiler still find several instances (130 with (a) alone). I did not find out why. And an instance can be missing because
nothing alive builds the value (OP-19): then the call is one that never runs with that value (READ, not tested).

## R38: a second caller gets a function generated again with the same output

**Example** (case `hof2`). `Mmm` calls `Hof.app f n`. Now `Zzz` starts to call `Hof.app` with its own function. `Mmm` is generated again, with
identical text.

**Why it happens.** Each call has a record that can hold the note "the code behind this function value is X". AbiCloning also writes it for
`Hof.app f n`, where the callee is known by name. Code generation does not read it there (`GenerateMlir/Expr.elm:1806`), but the cache key contains it
(`GenerateMlir/Slices.elm:1435`). A second instance of `Hof.app` changes the note.

**The spooky question.** "Do all instances of the function I call by name agree on one body?" The answer is not used.

**Cure.** `annotateExprCalls` in `MonoOpt/GlobalOptimize.elm` copies the note into the final record. Leave it out when nobody reads it: a
`CallDirectFlat` call, or a `CallDirectKnownSegmentation` call of a global or kernel function that supplies exactly the first stage
(`isPlainDirectCall`, 38 lines). Not chosen: leaving it out of the key only. Then the key repeats a rule of code generation, and a mistake gives a wrong cache hit.

**Tried?** `b-r38`, MEASURED:
- `hof2`: Mmm is no longer generated. `arity-set`: Bas is no longer generated. `tie4`: Drv's existing function no longer changes.
- Test programs: 0 of 764 MLIR files differ. The compiler's code: 66,796 of 66,796 functions identical.

**Cost.** Code size and speed: none, since the output is identical. Compile time: not measured.

**Risk.** If code generation later reads the note on such calls, it finds none and makes the ordinary direct call. No invariant is touched.

**What is left.** A call with more arguments than the first stage does read the note. b-r42 fills it from the callee itself (`stampOwnFirstStage`).

## R42: another copy of the same lambda changes which copy is called

**Example** (case `rep6i`). `Lib.tw k n = Mid.run (\x -> ...) n`. The inliner copies `tw`, with its lambda, into its callers. `Mid.run` calls the
lambda directly, so it must name one copy. When `Aaa` starts to call `Lib.tw`, `Mid.run` names Aaa's copy instead of the one it named before.

**Why it happens.** `collectInstances` (`AbiCloning.elm:354`) collects all copies. `joinGroup` (line 732) picks the one with the least name, and
gives up if two copies differ.

**The spooky questions.** "Which copy has the least name?" and "Are all copies in the program the same?"

**Cure: the home copy.** Call the copy in the *home*, the function whose source contains the lambda. All other copies come from it by inlining. That is certain if the
home takes and returns no functions: then the home has one instance per type.
- `Prune.elm`: `withMemberHomes` notes the homes before inlining; `soleHome` gives the one home; `pruneAfterInline` (line 148) keeps a home that is still called.
- `AbiCloning.collectInstances`: for a lambda with a sole home, only the home's copy counts.

**Where it does not reach.** If the home takes a function (`List.map f xs`), it can have several instances with the same lambda entry.
Of 45,956 lambdas in the compiler, 22,468 have a home without functions, 21,418 have one home with functions, 2,067 have several homes.
Three ways to treat the last two groups (MEASURED on the compiler's code; the third also contains R37 (a) and R38):

| rule | fast calls | of these, lambdas | verdict |
|---|---|---|---|
| unchanged | 30,067 | 26,409 | |
| old rule for them (b-r42 with switch 8; default in b-fin) | 29,700 | 26,027 | partial cure |
| never a fast call (b-r42 as built) | 11,531 | 7,874 | full cure, loses 62% of the fast calls |
| fast call if there is one home | 27,748 | 25,895 | no cure: asks "exactly one?" again |

I recommend the partial cure, and to call it partial: only about 30% of the fast calls of lambdas (7,874 of 26,027) are then free of other modules.
A full cure needs a copy that can be named from the entry alone, for example one compiled for "any function". What it would cost is unknown.

**Tried?** MEASURED:
- `rep6i`: Mid is no longer generated (b-r42 and b-fin).
- Test programs: no printed output differs, with either the full or the partial rule.
- Partial rule on the compiler's code: functions +654 (homes kept alive), text 142.29 -> 143.04 MB.
- A copy that differs and so removes the fast call: I could not make one in a small program (`copy1i` to `copy4i`: the copies stay equal). In the compiler
  618 calls are turned down for this reason; with the partial rule 206.

**The arity half (OP-15, MO-14).** No program shows it. `arity-set` shows the R38 effect. The compiler has 5 calls, and the tests 9, whose list has
functions of different arity; I did not check whether one entry ever has two. Cure if needed (not built): take the arity from the function's own definition.

**Correction.** `rep7` does not show what the document says: a capture of another type gives another entry, so nothing is lost.

**Risk.** The home's code is called with values made by a copy. Both must capture the same values in the same order. The inliner keeps them (READ), and I compare the types
(no mismatch in the compiler). Two captures of the same type in another order would not be noticed. The old rule did notice it, because it compared
the bodies. Before adoption this needs an invariant next to LSS_008 and a check.

## R44: recursion through a function value blocks fast calls elsewhere

**Example.** `b f g y = s (k s) k f g y`: `s` is applied to something that holds `s`.

**Why it happens.** While an instance of `s` is translated, its type can already hold an entry for `s`. To stop an endless chain the compiler reuses that entry and
marks it "tied" (`Solver/Engine.elm:2050`). A tied entry gets no fast call anywhere (`Monomorphize.elm:5984`).

**The spooky question.** "Did any use of this function, anywhere, go through itself?"

**Tried to prove it**, MEASURED:
- 15 programs of several modules (`tie*`, `mutie*`, `self*` in `cases.py`). None that I ran with statistics (14) has a tied entry.
- 11 programs of one module (`b/tie`). `V1` has a tied entry. `V3`, the same with one ordinary use of `s` added, has none. So the mark does depend on
  other callers. But no function except the edited `main` has other code. The same holds for `W5` and `W9`.
- Test programs: 8 tied entries in 5 programs. The compiler: 2. In neither was a call turned down because of one.

**Cure.** None now. MO-18 and MO-19 describe what could happen, not something I saw. For lambdas with a home without functions, R42 answers the same question
from the home. Storing the mark with the function that caused it would only move the question.

**Cost, risk.** None. Do not simply remove the mark: it is what stops the endless chain (LSS_018).

## Files

- Variants: `/tmp/fix/v/b-{r36,r37,r38,r42,spine,all,fin}`, each with `changes.patch` and `eco`. b-r42, b-all and b-fin hold test switches (`test.permutePicks`
  8, 16, 24, 32), which must go before use. In b-r42 the default is "never a fast call"; in b-all and b-fin it is the partial rule. b-all is b-fin without R37 (b).
- `/tmp/fix/b`: `cases.py`, `ops.py` (counts call forms), `census/*.log` (statistics), `e2e-*.txt`, `self-*.txt`.
