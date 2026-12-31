module Compiler.LocalOpt.Typed.UnusedLocalTest exposing (suite)

{-| Tests that typed local optimization leaves out a local function that nothing uses, with what only it needs.

Monomorphization makes a copy of every local definition that is there, and that copy asks for what it uses. So a function that nothing
uses could make a program endless (MONO\_055) that Elm compiles and runs.

Each program is a definition `testValue` with a `let`. The global `g` is used in some of its definitions, and the test looks at
whether `testValue` still depends on `g`.

  - Left out: a function alone, one written as a lambda, one that calls itself in tail position or not, two that call each
    other, one used only by another that is left out, and one inside a function that is used.
  - Kept: a function used in the body, in a value, by a function that is used, and in tail position of a function; and one that has
    the name of an unused one in another scope.
  - Kept: a value that nothing uses, also one whose value is a function made by a call, since Elm works it out, and it can crash or
    write to the console.

-}

import Compiler.Core.Annotation as A
import Compiler.Elm.Interface.Basic as Basic
import Compiler.IR.Source as Src
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.Parse.Module as Parse
import Data.Map
import Data.Set as EverySet
import Dict
import Expect
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| All tests of the module.
-}
suite : Test
suite =
    Test.describe "Unused local functions"
        [ Test.describe "are left out" (List.map (check False) leftOut)
        , Test.describe "but not what is used, and no values" (List.map (check True) kept)
        ]


leftOut : List ( String, String, String )
leftOut =
    [ ( "a function", "unused y = g y", "1" )
    , ( "a lambda", "unused = \\y -> g y", "1" )
    , ( "a function that calls itself last", "unused y = if y == g 1 then y else unused 1", "1" )
    , ( "a function that calls itself", "unused y = if y == 1 then y else g (unused 1)", "1" )
    , ( "two that call each other", "one y = if y == 1 then y else two (g y)\n        two y = one y", "1" )
    , ( "a function used by an unused one", "one y = g y\n        two y = one y\n        three y = two (one y)", "1" )
    , ( "a function in a used one", "used y =\n            let\n                unused z = g z\n            in\n            y", "used 1" )
    , ( "a function used by an unused one that calls itself last", "one y = g y\n        two y = if y == 1 then one y else two 1", "1" )
    ]


kept : List ( String, String, String )
kept =
    [ ( "a function used in the body", "used y = g y", "used 1" )
    , ( "a function used in a value", "used y = g y\n        value = used 1", "1" )
    , ( "a function used by a used one", "one y = g y\n        two y = one y", "two 1" )
    , ( "a function used by one that calls itself last", "one y = g y\n        two y = if y == 1 then one y else two 1", "two 1" )
    , ( "a used function that calls itself last", "used y = if y == 1 then g y else used 1", "used 1" )
    , ( "two that call each other", "one y = if y == 1 then y else two (g y)\n        two y = one y", "two 1" )
    , ( "a name that is not used in another scope", "a =\n            let\n                name y = g y\n            in\n            name 1\n        b =\n            let\n                name y = y\n            in\n            2", "a" )
    , ( "a value", "unused = g 1", "1" )
    , ( "a value that is a function", "unused = h (g 1)", "1" )
    , ( "a pattern", "( unused, _ ) = ( g 1, 2 )", "1" )
    ]


check : Bool -> ( String, String, String ) -> Test
check needsG ( name, definitions, body ) =
    Test.test name <|
        \_ ->
            case parse (program definitions body) |> Result.andThen Pipeline.runToTypedOpt of
                Err message ->
                    Expect.fail message

                Ok { localGraph } ->
                    let
                        (TOpt.LocalGraph data) =
                            localGraph
                    in
                    Data.Map.values data.nodes
                        |> List.filterMap depsOf
                        |> List.map (List.member "g")
                        |> List.filter identity
                        |> Expect.equal
                            (if needsG then
                                [ True ]

                             else
                                []
                            )


{-| The names of the globals that a definition depends on. Only `testValue` can depend on `g`.
-}
depsOf : TOpt.Node id -> Maybe (List String)
depsOf node =
    let
        names deps =
            Just (List.map (\(TOpt.Global _ name) -> name) (EverySet.toList deps))
    in
    case node of
        TOpt.Define _ deps _ ->
            names deps

        TOpt.TrackedDefine _ _ deps _ ->
            names deps

        _ ->
            Nothing


program : String -> String -> String
program definitions body =
    "module Test exposing (..)\n\n\ng : Int -> Int\ng x =\n    x\n\n\nh : Int -> Int -> Int\nh _ x =\n    x\n\n\ntestValue : Int\ntestValue =\n    let\n        "
        ++ definitions
        ++ "\n    in\n    "
        ++ body
        ++ "\n"


parse : String -> Result String Src.Module
parse source =
    case Parse.fromByteString Parse.Application source of
        Ok (Src.Module m) ->
            Ok (Src.Module { m | imports = List.filter isMockImport m.imports })

        Err _ ->
            Err ("fixture does not parse:\n" ++ source)


isMockImport : Src.Import -> Bool
isMockImport (Src.Import ( _, A.At _ name ) _ _) =
    Dict.member name Basic.testIfaces
