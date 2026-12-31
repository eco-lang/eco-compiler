# Every read of something outside the spec being rewritten

Read in `/work/compiler/src/Compiler` (Dec 28). All rows are R (read in code) unless "M" is given. Line numbers are of that tree.
S = the spec worked on. **Answer**: v value, p presence, n count, o order. **Neg**: does "no / not there" change what is made of S.
**Reach**: V = S's node visibly names it; T = reached through what S names (transitively); X = nothing in S's node names it.
**Plan** = what covers it in `/work/plans/per-module-work-skipping.md`: a rule number, a fact, or NONE / UNNAMED (the text does not say it, a reader could miss it).

## A. Registry passes (`Monomorphize/Solver/Monomorphize.elm` = SM, `Prune.elm`, `IR/Mono/StableNames.elm`)
Stage 4 of the plan for most; what they leave in the graph is read by stage 3.

| # | Where | Question | Key | Answer | Neg | Reach | Plan |
|---|---|---|---|---|---|---|---|
| A1 | SM 1501, 1539 `reachableSpecs`, `dropUnreachable` | is S live | spec | p | yes | X | Graph, 3, 5 |
| A2 | SM 1919 `settleVarLambda` | homes of ALL closures of a member | member | v, n | yes | X | 3 (all closures), 4 |
| A3 | SM 2146 `varSuccPass` | declared arity; member id of a partial application | global | v, o (numbering) | no | V | 4 |
| A4 | SM 1585 `canonicalMergeRemap`, 1402 | which of several equal specs wins | equal content | o (least key, tie by SpecId) | no | X | named in "first attempt" list |
| A5 | SM 5741, 5799 `buildMemberOrigins`, 5814 `prefixIsFixed` | does the DECLARED type of the member's global fix its first arguments | member -> global | v (Bool) | yes | X | **NONE (M: changes output)** |
| A6 | SM 5859 `ctorBackedGlobal` | is the global a constructor behind up to 8 aliases | global | v | yes | T | 3 ("what aliases stand for"), named only for the inliner |
| A7 | SM 5748 `lssBlockedMembers` = `muTied` (Engine 2043) | is the member blocked | member | p | yes | X | **UNNAMED** (prototype stores it) |
| A8 | Prune `pruneUnreachableSpecs` | constructor shapes used by live parts | type | v | yes | X | Adds |
| A9 | Prune `pruneAfterInline` | is S used after inlining, incl. `AbiCloning.calledHomes` (1241) | spec | p | yes | X | Graph; **the `calledHomes` edge is in no node: UNNAMED** |
| A10 | StableNames 496 | does another live spec have the same 52-bit symbol hash | symbol | n, o | yes | X | UNNAMED; practically never |
| A11 | StableNames 630, `Backend.lambdaNamingOf`, `AbiCloning` 3618-3649 | crash if two owners / two names clash | hash | p | - | X | UNNAMED: a partial build cannot report it |

## B. Representation (`MonoOpt/RepresentationChoice`, `KernelVisible`, `NullableMaybe`, `EraseWrappers`, `Monomorphize/RepresentationMeets`)

| # | Where | Question | Key | Answer | Neg | Reach | Plan |
|---|---|---|---|---|---|---|---|
| B1 | RepresentationMeets 195-227 `ofFacts`/`useMeets` | the callee's `nodeType` and `via`, met with S's use type | spec | v | no | V | **UNNAMED**: an "add" made from TWO parts |
| B2 | KernelVisible 268 `rootsOf` | types a kernel sees, all parts; flags decoder's node | type | p | yes | X | Adds |
| B3 | NullableMaybe `choose` | is type t on either side of an unequal meet | type | p | yes | X | 2 (null word), Adds |
| B4 | EraseWrappers 820 `choose` | is EVERY instance of the constructor erasable; cycles; meets | type constructor | p, all-of | yes | X | 2 (erasure), Adds |
| B5 | EraseWrappers 992 `planFrom` | which spec is which constructor; shape collision "first wins" | spec | v, o | yes | V | 2, 3 |
| B6 | the rewrites, per type in S's node | what does t become | type | v | yes | V | 2 |

## C. Inliner, known constructors, homes (`InlineSimplify` = IS, `KnownCtorCase`, `LambdaHome`)

| # | Where | Question | Key | Answer | Neg | Reach | Plan |
|---|---|---|---|---|---|---|---|
| C1 | IS 5582 `inlineCandidates` | may g be copied, and its body | spec | v, p | yes | V, then T through copied bodies | Offers, 3; **source may have no part (M, see report)** |
| C2 | IS 2614 `loopifiables` | is g a loop-able function | spec | v | yes | V | Offers |
| C3 | IS 4824 `specArities`/`arityFrom` | arity of g through up to 4 aliases | spec | v | yes | T | 3 |
| C4 | IS 3302, 2301 `registry` | name and type of g | spec | v | no | V | own key |
| C5 | IS 3137 `isRecursive` | is g on a call cycle | spec | p | yes | X | 3 (index) |
| C6 | IS 1515 `rootPackageOf main` | main's package | program | v | no | X | a program setting |
| C7 | IS threaded `lambdaCounter` | next number | program | o | no | X | numbers must not enter a digest |
| C8 | KnownCtorCase 247, 259 | is g a constructor / constant constructor | spec | v | yes | V | 3 (ask before) |
| C9 | LambdaHome `soleHomes` | is there exactly ONE home for m | member | n | yes | X | 3, 4 |

## D. Global optimization (`GlobalOptimize` = GO, `MemberArity`, `AbiCloning` = AC, `CafHoist`, `CsePurity`)

| # | Where | Question | Key | Answer | Neg | Reach | Plan |
|---|---|---|---|---|---|---|---|
| D1 | GO 450 `cafOf` | was g split into a constant | spec | v | yes | V | 5 |
| D2 | GO 1037, 1106, 1258 `callees` | staging of g; missing -> `StageCurried` without an error | spec | v | yes | V | Offers, 3 |
| D3 | GO 1611 / MemberArity 180 `closureArities` | arities over all closures of m | member | v (set) | yes | X | 4 |
| D4 | MemberArity 215-245 `globalArity` | arities over ALL specs of a global; none -> `noSpec` | global | v (set), p | yes | X | 3 names only `papResolve`, `matchSpec`: **UNNAMED** |
| D5 | AC 1361, 2834 ff `index` | groups of closures of m by layout; unanimous; flags | member | v, n | yes | X | 4 |
| D6 | AC 3728 `origins` | what is m if no closure carries it, held count, `fixed` flag | member | v | yes | X | **NONE for `fixed`** (= A5) |
| D7 | AC 3838 `papResolve` | the one spec of a global that fits | global, layout | n | yes | X | 3 |
| D8 | AC 4017 `matchSpec` | same | global, layout | n | yes | X | 3 |
| D9 | AC 3946 `functions` (used 1201, 2255, 2266, 2343, 2424, 3844) | parameters of g | spec | v | yes | V/X | Offers |
| D10 | AC 2167, 2485 `specGlobals` | which global is g | spec | v | no | V | own key |
| D11 | AC 1344-1427 `forwarders` | does g only pass its argument on | spec | v | yes | V | Offers |
| D12 | AC 995 early exit | is there any singleton member in the program | program | p | yes | X | UNNAMED; practically always yes |
| D13 | CafHoist 1654 `ctorSpecs`, 1864 `bytesSpecs` | constructor / bytes function? | spec | v | yes | V | 3 (ask before) |
| D14 | CafHoist 735 `hoistSymbols` | users of a hoisted constant | constant | p, o | yes | X | 5 |
| D15 | CafHoist 1126 / CsePurity `safeSpecs` | is g pure, transitively | spec | v | yes | T | off when full hoisting |

## E. Code generation (`GenerateMlir`)

| # | Where | Question | Key | Answer | Neg | Reach | Plan |
|---|---|---|---|---|---|---|---|
| E1 | `registry` symbols: Expr 356, 805, 3890, 4247, 4443, 7425, 9246, 9249; Functions 181, 494, 1018, 1021 | symbol of g | spec | v | no | V | own key |
| E2 | `lookupSpecKey`: Expr 3639, 4317, Slices 1362, ConstThunks 210, BytesFusion ~14 | global of g | spec | v | yes | V/T | own key |
| E3 | `signatureOf`: Expr 809, 2795, 3031, 3893, 4238, 4447, 7428 (crash); Slices 1200 (writes 0) | signature | spec | v | yes | V | 3 |
| E4 | `inlineBodies`: Expr 3500, Slices 525 (built Backend 152, 372) | body for bytes fusion, not recursive | spec | v, p | yes | T | 1, 3, Offers |
| E5 | `lambdaSymbols`: Expr 1320, Slices 1228 | symbol of a closure | owner, place | v | no | V/X | 4 |
| E6 | `ctorBySpec`: Expr 3823, 4088, 4148, 4207, 5481, 7159, 7370, TailRec 544 | constructor? | spec | v | yes | V | 3 |
| E7 | `arity0BySpec`: Expr 816, Functions 744, Slices 489 | constant thunk? (ConstThunks 151, chain) | spec | v | yes | T | 1 |
| E8 | `sretPromoted`: Expr 3832, 7327, 7458, Functions 604-620, 957 (StructReturn 298, 382) | result in pieces? (chain) | spec | p | yes | T | 1 |
| E9 | `psplitPromoted`: Expr 3730, 5668, 7164, 7491, TailRec 468 (ParamSplit 167) | parameters split? (chain) | spec | v | yes | T | 1 |
| E10 | `hashedPromoted`: Expr 4202, 4207, Functions 505 (HashedSpine 558) | do CALLERS want a hashed twin; first template wins | spec | p, o | yes | X | 1 (searched anew); the order is UNNAMED |
| E11 | `listTemplates`: Functions 955 (`ListTemplate.deriveFrom` 209, 379, `stampOf` 548-573) | callee of the template, through the hints of up to two more specs | spec | v | yes | T | **UNNAMED**: a chain like rule 1's |
| E12 | `entryMainSpec`: Functions 521, Slices 371 | is S main | program | v | yes | X | part of the slice |
| E13 | `Layouts` + guard, about 14 sites | layout of t | type | v | crash | V | 2; **already one logged, guarded interface** |
| E14 | Units 260 `plan` | number of specs in the module; is the owner there | module | n, p | yes | X | 3, 5 |

## Counts
55 questions. By reach: 27 are X, which no walk over S's references can find.
Lookup sites: about 75 in code generation, about 14 of them layouts; about 35 in the late passes; about 10 in the registry passes (count by grep and reading, +-10).
By access path, after grouping: facts of a spec (C1-C4, C8, D1, D2, D9-D11, D13, E1-E9, E11), facts of a type (B3-B6, E13), facts of a member (A2, A5-A7, C9, D3, D5, D6), all specs of a global (D4, D7, D8), position in the graph (A1, A9, C5, D14, E10), module / program (A4, A10, C6, D12, E12, E14).
