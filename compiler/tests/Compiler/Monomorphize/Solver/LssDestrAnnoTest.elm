module Compiler.Monomorphize.Solver.LssDestrAnnoTest exposing (suite)

{-| Tests `Mono.enrichAnnotations`, with which the solver engine recovers the lambda
sets of a variable that a `case` branch binds to a constructor's function-typed
field.

A _lambda set_ is the set of functions that may reach an arrow, and
`Mono.LambdaSetAnno` records it on every `MFunction`: `LSet` names the members,
`LVar` means the set is not yet determined, and `LTop`, written ⊤, means the set
is not known. The solver first types such a variable from its canonical type,
which puts ⊤ on the arrows written in that type, and then merges in the type of
the value being destructured, followed down to the field (in
`Compiler.Monomorphize.Solver.Translate`, the private `specializeDestructor`). A
merge that dropped a set would lose the direct calls that the set allows.

  - On one-arrow `Int -> Int` types, through the head annotation: a set is kept
    against `LVar` or `LTop` on the other side, a set on the other side replaces
    `LVar` or `LTop`, and two sets give their union (`[ 7 ]` and `[ 9 ]` give
    `[ 7, 9 ]`).
  - The first type is returned unchanged when the second has a different number of
    parameters at the head arrow.

Among what is not tested: `LPartial` (`Compiler.IR.MonoLPartialTest` has it), and
shape mismatches other than a parameter count.

-}

import Compiler.IR.Mono as Mono
import Expect
import Test exposing (Test)


{-| The tests the module docstring describes.
-}
suite : Test
suite =
    Test.describe "destructor-bound annotations"
        [ Test.test "enrichAnnotations never downgrades a set (re-landed pin)" <|
            \() ->
                let
                    setSide =
                        Mono.mFunction (Mono.LSet [ 7 ]) [ Mono.MInt ] Mono.MInt

                    varSide =
                        Mono.mFunction (Mono.LVar 3) [ Mono.MInt ] Mono.MInt

                    topSide =
                        Mono.mFunction Mono.topPoison [ Mono.MInt ] Mono.MInt

                    twoSide =
                        Mono.mFunction (Mono.LSet [ 9 ]) [ Mono.MInt ] Mono.MInt
                in
                Expect.equal
                    [ Mono.headAnno (Mono.enrichAnnotations setSide varSide)
                    , Mono.headAnno (Mono.enrichAnnotations setSide topSide)
                    , Mono.headAnno (Mono.enrichAnnotations varSide setSide)
                    , Mono.headAnno (Mono.enrichAnnotations topSide setSide)
                    , Mono.headAnno (Mono.enrichAnnotations setSide twoSide)
                    ]
                    [ Mono.LSet [ 7 ]
                    , Mono.LSet [ 7 ]
                    , Mono.LSet [ 7 ]
                    , Mono.LSet [ 7 ]
                    , Mono.LSet [ 7, 9 ]
                    ]
        , Test.test "structure is untouched on shape mismatch (MONO_029 pin)" <|
            \() ->
                let
                    structural =
                        Mono.mFunction Mono.topAbi [ Mono.MInt, Mono.MInt ] Mono.MInt

                    mismatched =
                        Mono.mFunction (Mono.LSet [ 5 ]) [ Mono.MInt ] Mono.MInt
                in
                Expect.equal structural (Mono.enrichAnnotations structural mismatched)
        ]
