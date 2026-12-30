module Compiler.Monomorphize.HoleyAliasLocalRecTest exposing (suite)

{-| Tests of two places where monomorphization could give a value the type of
another, so that an `Int` is read as a `Float` or the reverse. Both run the solver
engine, the default. The substitution engine is left out on purpose, as a setting that
is not the default.

The first is a type alias with two parameters in a constructor's field. Such an alias
is _holey_: its body still names the parameters. If both got one id, both parts of a
`Pair Int Float` would get the same type. The test checks the field types in the
constructor shapes of `Box`, `RBox` and `GBox`, of which `GBox` uses its two
parameters in opposite orders in its two fields.

The second is a local recursive function, not tail recursive, used at `Int` and at
`Float`. Monomorphization makes a copy for each, named `sumL` and `sumL$1`. The test
checks that there are at least two copies and that none refers to another's
name, as it would if a copy's recursive call kept the old name.

The programs `HoleyAliasTwoParamsTest` and `LocalMultiNonTailRecTest` in
`test/elm/src` run similar code.

-}

import Array
import Compiler.Elm.Package as Pkg
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as MonoTraverse
import Compiler.IR.Source as Src
import Compiler.Parse.Module as Parse
import Dict
import Expect
import Hash
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| A program whose constructors `Box`, `RBox` and `GBox` have fields of the
two-parameter aliases `Pair` and `Rec`.
-}
holey : String
holey =
    """module Test exposing (..)

import Basics exposing (..)

type alias Pair a b = ( a, b )
type alias Rec a b = { first : a, second : b }
type Box = Box (Pair Int Float)
type RBox = RBox (Rec Int Float)
type GBox x y = GBox (Pair x y) (Rec y x)

unbox : Box -> ( Int, Float )
unbox (Box ( n, s )) = ( n + 0, s * 1.0 )

runbox : RBox -> ( Float, Int )
runbox (RBox r) = ( r.second * 1.0, r.first * 1 )

gfirst : GBox Int Float -> Int
gfirst (GBox ( a, _ ) _) = a + 0

testValue : Int
testValue =
    let
        ( n, _ ) = unbox (Box ( 42, 1.5 ))
        ( _, i ) = runbox (RBox { first = 7, second = 2.5 })
    in
    n + i + gfirst (GBox ( 0, 1.5 ) { first = 1.5, second = 0 })
"""


{-| A program that uses the local function `sumL` on a list of `Int` and on a list
of `Float`.
-}
localRec : String
localRec =
    """module Test exposing (..)

import Basics exposing (..)

testValue : Float
testValue =
    let
        sumL xs =
            case xs of
                [] -> 0
                x :: rest -> x + sumL rest
        a = sumL [ 1, 2, 3 ]
        b = sumL [ 0.5, 1.5, 2.0 ]
    in
    toFloat a + b
"""


{-| Parses `src` as a module of elm/core, compiles it with `engine` and checks the
graph with `k`. Fails when `src` does not parse or compile.
-}
run : String -> (Src.Module -> Result String Mono.MonoGraph) -> (Mono.MonoGraph -> Expect.Expectation) -> () -> Expect.Expectation
run src engine k _ =
    case Parse.fromByteString (Parse.Package Pkg.core) src of
        Err _ ->
            Expect.fail "fixture does not parse"

        Ok m ->
            case engine m of
                Err e ->
                    Expect.fail ("fixture does not compile: " ++ e)

                Ok g ->
                    k g


{-| Monomorphizes a module with the solver engine and the production
configuration, except that the representation passes are off.
-}
solver : Src.Module -> Result String Mono.MonoGraph
solver =
    -- Wrapper erasure would remove the shapes of the wrapper types under test.
    Pipeline.runToMonoWith (Pipeline.withoutReprPasses Pipeline.productionConfig) >> Result.map .monoGraph



-- HOLEY ALIASES


{-| Returns the field types of every ctor shape of `name`, one list per shape.
-}
shapesOf : String -> Mono.MonoGraph -> List (List Mono.MonoType)
shapesOf name (Mono.MonoGraph g) =
    Mono.layoutMapValues g.ctorShapes
        |> List.concat
        |> List.filter (\c -> c.name == name)
        |> List.map .fieldTypes


{-| Tells whether a type is the tuple `( Int, Float )`.
-}
isPairIntFloat : Mono.MonoType -> Bool
isPairIntFloat t =
    case t of
        Mono.MTuple (Mono.T2 first second) ->
            Hash.value first == Mono.MInt && Hash.value second == Mono.MFloat

        _ ->
            False


{-| Tells whether a type is a record whose `first` is an `Int` and whose `second`
is a `Float`.
-}
isRecIntFloat : Mono.MonoType -> Bool
isRecIntFloat t =
    case t of
        Mono.MRecord fields ->
            Maybe.map Hash.value (Dict.get "first" fields) == Just Mono.MInt && Maybe.map Hash.value (Dict.get "second" fields) == Just Mono.MFloat

        _ ->
            False


{-| Tells whether a type is a record whose `first` is a `Float` and whose `second`
is an `Int`.
-}
isRecFloatInt : Mono.MonoType -> Bool
isRecFloatInt t =
    case t of
        Mono.MRecord fields ->
            Maybe.map Hash.value (Dict.get "first" fields) == Just Mono.MFloat && Maybe.map Hash.value (Dict.get "second" fields) == Just Mono.MInt

        _ ->
            False


{-| Checks that the graph has a shape for the constructor `name` and that `ok`
holds for the field types of each one.
-}
expectShapes : String -> (List Mono.MonoType -> Bool) -> Mono.MonoGraph -> Expect.Expectation
expectShapes name ok graph =
    case shapesOf name graph of
        [] ->
            Expect.fail ("no ctor shape for " ++ name)

        shapes ->
            if List.all ok shapes then
                Expect.pass

            else
                Expect.fail (name ++ " has a wrong field type: " ++ String.join "; " (List.map (List.map Mono.monoTypeToDebugString >> String.join ", ") shapes))


{-| Checks the shapes of `holey`: `Box` holds `( Int, Float )`, `RBox` a record of
an `Int` and a `Float`, and `GBox` that tuple and a record of a `Float` and an `Int`.
-}
holeyChecks : Mono.MonoGraph -> Expect.Expectation
holeyChecks =
    Expect.all
        [ expectShapes "Box" (\fs -> List.map isPairIntFloat fs == [ True ])
        , expectShapes "RBox" (\fs -> List.map isRecIntFloat fs == [ True ])
        , expectShapes "GBox" (\fs -> List.map2 (<|) [ isPairIntFloat, isRecFloatInt ] fs == [ True, True ])
        ]



-- LOCAL RECURSION


{-| Returns the references, in the right-hand side of each `let` definition of a
`sumL` instance, to a local name that starts with `sumL` but is not the instance's
own. Each is written `definition -> reference`.
-}
foreignSelfRefs : Mono.MonoGraph -> List String
foreignSelfRefs (Mono.MonoGraph g) =
    let
        refsIn defName rhs =
            MonoTraverse.foldExpr
                (\x acc ->
                    case x of
                        Mono.MonoVarLocal v _ ->
                            if String.startsWith "sumL" v && v /= defName then
                                (defName ++ " -> " ++ v) :: acc

                            else
                                acc

                        _ ->
                            acc
                )
                []
                rhs

        visit e acc =
            case e of
                Mono.MonoLet (Mono.MonoDef n rhs) _ _ ->
                    if String.startsWith "sumL" n then
                        refsIn n rhs ++ acc

                    else
                        acc

                _ ->
                    acc
    in
    Array.foldl
        (\mn acc ->
            case mn of
                Just (Mono.MonoDefine e _) ->
                    MonoTraverse.foldExpr visit acc e

                _ ->
                    acc
        )
        []
        g.nodes


{-| Returns the names of the `sumL` instances defined by a `let`.
-}
sumLDefs : Mono.MonoGraph -> List String
sumLDefs (Mono.MonoGraph g) =
    Array.foldl
        (\mn acc ->
            case mn of
                Just (Mono.MonoDefine e _) ->
                    MonoTraverse.foldExpr
                        (\x a ->
                            case x of
                                Mono.MonoLet (Mono.MonoDef n _) _ _ ->
                                    if String.startsWith "sumL" n then
                                        n :: a

                                    else
                                        a

                                _ ->
                                    a
                        )
                        acc
                        e

                _ ->
                    acc
        )
        []
        g.nodes


{-| Checks that a graph has at least two `sumL` definitions and that
`foreignSelfRefs` finds nothing in it.
-}
localRecChecks : Mono.MonoGraph -> Expect.Expectation
localRecChecks =
    Expect.all
        [ \gr -> Expect.atLeast 2 (List.length (sumLDefs gr))
        , \gr -> Expect.equal [] (foreignSelfRefs gr)
        ]


{-| One test for each fixture program.
-}
suite : Test
suite =
    Test.describe "Holey alias ctor shapes and local non-tail recursion at two types"
        [ Test.test "multi-parameter Holey alias shapes (solver)" (run holey solver holeyChecks)
        , Test.test "local non-tail recursion calls its own instance (solver)" (run localRec solver localRecChecks)
        ]
