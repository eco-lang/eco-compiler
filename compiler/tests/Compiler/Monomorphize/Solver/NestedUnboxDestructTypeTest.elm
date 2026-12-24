module Compiler.Monomorphize.Solver.NestedUnboxDestructTypeTest exposing (suite)

{-| Checks the type that monomorphization gives a `let` destructure which reaches a
number-polymorphic value through two nested single-constructor wrappers:
`(Outer (Inner y)) = o`, with `o = Outer (Inner 1)` and `y` used as a `Float`. If
`y` were typed `MInt` there, `y + 0.5` would call the kernel function for adding
floats with an integer operand, and code generation would crash with "Kernel
signature mismatch for Elm\_Kernel\_Basics\_add\_Float".

The typed optimizer is meant to give this shape: the name it binds to `o` keeps
`o`'s scheme type `Outer number`, while `y` has a generalized number variable of
its own, so the use of `y` as a `Float` does not reach `o` by itself.
The solver engine builds one instance of the root `o` for each type at which a
destructured number name is used (`refineRootInstance` in
`Compiler.Monomorphize.Solver.Translate`). The shape is hard for it because the
declared type of `Outer`'s field is `Inner a`, not a bare type parameter: where no
instance can be built, `y` keeps the default type, `Int`.

Each of the three tests compiles one fixture and requires at least one destructor
whose path ends in an unbox step, and `MFloat` as both the path type and the
destructor type of each such destructor. The fixtures destructure a name bound to
the value, the constructed value itself, and a two-field constructor whose first
field is `Inner a`.

The tests run with the representation passes off
(`TestPipeline.withoutReprPasses`): wrapper erasure removes the unbox steps
they look at.

Among what is not tested: the substitution engine, and the code generated.
`test/eco-elm/src/NestedUnboxLetDestructFloatTest.elm` compiles and runs a program
with the first shape.

-}

import Array
import Compiler.Elm.Package as Pkg
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as MonoTraverse
import Compiler.IR.Source as Src
import Compiler.Parse.Module as Parse
import Expect
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| Returns the source of a module that declares the wrapper types and a
`testValue` with the bindings `body`, which must bind `y`, and the result
`y + 0.5`.
-}
fixture : String -> String
fixture body =
    """module Test exposing (..)

import Basics exposing (..)

type Outer a = Outer (Inner a)
type Inner a = Inner a
type Two a = Two (Inner a) Int

testValue : Float
testValue =
    let
""" ++ body ++ """
    in
    y + 0.5
"""


{-| The pattern `(Outer (Inner y))` on a name bound to `Outer (Inner 1)`. The
field of `Outer` is `Inner a`, not a bare type parameter.
-}
source : String
source =
    fixture """        o = Outer (Inner 1)
        (Outer (Inner y)) = o"""


{-| The same pattern on the constructed value directly.
-}
sourceDirect : String
sourceDirect =
    fixture """        (Outer (Inner y)) = Outer (Inner 1)"""


{-| The pattern `(Two (Inner y) _)`, on a constructor with two fields, which is
therefore not a wrapper; its first field is `Inner a`.
-}
sourceNormal : String
sourceNormal =
    fixture """        o = Two (Inner 1) 3
        (Two (Inner y) _) = o"""


{-| Returns the name, path type and destructor type of every destructor, in the
definitions and tail-recursive functions of the graph, whose path ends in a
`MonoUnbox`.
-}
unboxDestructors : Mono.MonoGraph -> List ( String, Mono.MonoType, Mono.MonoType )
unboxDestructors (Mono.MonoGraph g) =
    let
        visit sub acc =
            case sub of
                Mono.MonoDestruct (Mono.MonoDestructor name (Mono.MonoUnbox pathType _) dType) _ _ ->
                    ( name, pathType, dType ) :: acc

                _ ->
                    acc
    in
    Array.foldl
        (\maybeNode acc ->
            case maybeNode of
                Just (Mono.MonoDefine e _) ->
                    MonoTraverse.foldExpr visit acc e

                Just (Mono.MonoTailFunc _ e _) ->
                    MonoTraverse.foldExpr visit acc e

                _ ->
                    acc
        )
        []
        g.nodes


{-| Returns a message for each destructor whose path type or own type is not
`MFloat`, or one message when there are no destructors.
-}
problems : List ( String, Mono.MonoType, Mono.MonoType ) -> List String
problems found =
    if List.isEmpty found then
        [ "no unbox destructor in the graph" ]

    else
        List.filterMap
            (\( n, p, d ) ->
                if p == Mono.MFloat && d == Mono.MFloat then
                    Nothing

                else
                    Just (n ++ ": path " ++ Mono.monoTypeToDebugString p ++ ", destructor " ++ Mono.monoTypeToDebugString d ++ " (want MFloat for both)")
            )
            found


{-| Parses `src`, monomorphizes it with `run`, and passes when `problems` finds
nothing wrong with its unbox destructors. `src` is parsed as a module of elm/core
because such a module gets no default imports, and the test interfaces lack some of
those.
-}
check : String -> (Src.Module -> Result String Mono.MonoGraph) -> () -> Expect.Expectation
check src run _ =
    case Parse.fromByteString (Parse.Package Pkg.core) src of
        Err _ ->
            Expect.fail "fixture does not parse"

        Ok m ->
            case run m of
                Err e ->
                    Expect.fail ("fixture does not compile: " ++ e)

                Ok graph ->
                    Expect.equal [] (problems (unboxDestructors graph))


{-| One test per fixture, under the default configuration without the
representation passes.
-}
suite : Test
suite =
    Test.describe "nested Unbox let destructure of a number-polymorphic value used as Float"
        [ Test.test "solver engine (default)" (check source (Pipeline.runToMonoWith (Pipeline.withoutReprPasses Pipeline.productionConfig) >> Result.map .monoGraph))
        , Test.test "solver engine, destructure of the constructed value" (check sourceDirect (Pipeline.runToMonoWith (Pipeline.withoutReprPasses Pipeline.productionConfig) >> Result.map .monoGraph))
        , Test.test "solver engine, Normal constructor field" (check sourceNormal (Pipeline.runToMonoWith (Pipeline.withoutReprPasses Pipeline.productionConfig) >> Result.map .monoGraph))
        ]
