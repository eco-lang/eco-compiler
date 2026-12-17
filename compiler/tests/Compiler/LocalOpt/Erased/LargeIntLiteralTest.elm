module Compiler.LocalOpt.Erased.LargeIntLiteralTest exposing (suite)

{-| Tests of what the erased path (JavaScript output) makes of an integer
literal whose value at type `Float` is not `toFloat` of its `Int`, here 2^63
(plans/eco-0.3.0-elm-exp-issue-fixes.md F3). Its `Int` is its digits modulo 2^64
(decision D1), so -2^63; its value at `Float` is 2^63.

Each definition is run through the front end as the erased path runs it:
canonicalization, `Compiler.Compile.typeCheck` (which also says which such
literals are used at `Int`), then `Compiler.LocalOpt.Erased.Module.optimize`.
The test reads the optimized node of one top-level definition.

What the tests establish:

  - Annotated `Float`: an `Opt.Float` of 2^63. Before the fix, an `Opt.Int` of
    -2^63.
  - A literal at `Float` inside an expression (`f * 2`): the same.
  - Annotated `Int`: an `Opt.Int` of -2^63, the wrap of D1, unchanged.
  - Unannotated, so of type `number`: an `Opt.Float` of 2^63. JavaScript has one
    value for every use of the definition, and it keeps the literal's exact value.
  - A literal of 2^53 + 3, which needs 54 significant bits: the parser accepts it
    (before the fix the JavaScript-hosted compiler rejected it with
    `NumberInexactOnHost`), and at `Float` it is 2^53 + 4.
  - A literal of 2^64 + 4096, whose `Int` wraps to the small 4096: an `Opt.Float`
    of 2^64 + 4096 (the literal's text, not its `Int`, says it is large).
  - A literal below 2^53 stays an `Opt.Int` whatever its type: its `Int` tells all.

-}

import Compiler.AST.SourceBuilder exposing (makeModule, unitExpr)
import Compiler.Compile as Compile
import Compiler.IR.Optimized as Opt
import Compiler.LocalOpt.Erased.Module as ErasedOptimize
import Compiler.IR.Source as Src
import Compiler.Parse.Module as M
import Compiler.Reporting.Result as RResult
import Data.Map
import Expect
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


source : String
source =
    """module Test exposing (..)


annotatedFloat : Float
annotatedFloat =
    9223372036854775808


inExpression : Float -> Float
inExpression f =
    f * 9223372036854775808


annotatedInt : Int
annotatedInt =
    9223372036854775808


unannotated =
    9223372036854775808


over53 : Float
over53 =
    9007199254740995


small : Float
small =
    42


wrapsSmall : Float
wrapsSmall =
    18446744073709555712
"""


{-| The optimized expression of the top-level definition `name`.
-}
optimizedBody : String -> Result String Opt.Expr
optimizedBody name =
    case parse source of
        Err e ->
            Err e

        Ok modul ->
            case Pipeline.runToTypeCheck modul of
                Err e ->
                    Err e

                Ok { canonical } ->
                    case Compile.typeCheck modul canonical of
                        Err _ ->
                            Err "fixture does not type check"

                        Ok ( annotations, env ) ->
                            case RResult.run (ErasedOptimize.optimize annotations env canonical) of
                                Err _ ->
                                    Err "erased optimization failed"

                                Ok (Opt.LocalGraph _ nodes _) ->
                                    findNode name nodes


{-| Parses the fixture, giving it the default imports of a
`Compiler.AST.SourceBuilder` module, as the mock interfaces expect.
-}
parse : String -> Result String Src.Module
parse text =
    case M.fromByteString M.Application text of
        Ok (Src.Module m) ->
            let
                (Src.Module template) =
                    makeModule "unused" unitExpr
            in
            Ok (Src.Module { m | imports = template.imports })

        Err _ ->
            Err "fixture does not parse"


findNode : String -> Data.Map.Dict String Opt.Global Opt.Node -> Result String Opt.Expr
findNode name nodes =
    case
        Data.Map.toList nodes
            |> List.filterMap
                (\( Opt.Global _ n, node ) ->
                    case node of
                        Opt.TrackedDefine _ expr _ ->
                            if n == name then
                                Just expr

                            else
                                Nothing

                        _ ->
                            Nothing
                )
    of
        expr :: _ ->
            Ok expr

        [] ->
            Err ("no node for " ++ name)


expectBody : String -> (Opt.Expr -> Bool) -> String -> () -> Expect.Expectation
expectBody name accept description _ =
    case optimizedBody name of
        Err e ->
            Expect.fail e

        Ok expr ->
            if accept expr then
                Expect.pass

            else
                Expect.fail ("`" ++ name ++ "` should be " ++ description ++ ", but is:\n" ++ Debug.toString expr)


isFloat : Float -> Opt.Expr -> Bool
isFloat value expr =
    case expr of
        Opt.Float _ v ->
            v == value

        _ ->
            False


isInt : Int -> Opt.Expr -> Bool
isInt value expr =
    case expr of
        Opt.Int _ v ->
            v == value

        _ ->
            False


{-| The body of `inExpression`, a function of `f`: its multiplication's second
argument.
-}
hasFloatArgument : Float -> Opt.Expr -> Bool
hasFloatArgument value expr =
    case expr of
        Opt.TrackedFunction _ (Opt.Call _ _ [ _, arg ]) ->
            isFloat value arg

        _ ->
            False


suite : Test
suite =
    Test.describe "erased path: integer literals at Float"
        [ Test.test "annotated Float: the exact value" <|
            expectBody "annotatedFloat" (isFloat 9.223372036854775808e18) "an Opt.Float of 2^63"
        , Test.test "inside an expression at Float: the exact value" <|
            expectBody "inExpression" (hasFloatArgument 9.223372036854775808e18) "a function multiplying by an Opt.Float of 2^63"
        , Test.test "annotated Int: the wrapped Int (D1)" <|
            expectBody "annotatedInt" (isInt (-4611686018427387904 * 2)) "an Opt.Int of -2^63"
        , Test.test "number-typed: the exact value" <|
            expectBody "unannotated" (isFloat 9.223372036854775808e18) "an Opt.Float of 2^63"
        , Test.test "54 significant bits at Float: accepted, correctly rounded" <|
            expectBody "over53" (isFloat 9007199254740996) "an Opt.Float of 2^53 + 4"
        , Test.test "2^64 + 4096, whose Int wraps to 4096: the exact value" <|
            expectBody "wrapsSmall" (isFloat 1.8446744073709555712e19) "an Opt.Float of 2^64 + 4096"
        , Test.test "below 2^53: an Opt.Int whatever its type" <|
            expectBody "small" (isInt 42) "an Opt.Int of 42"
        ]
