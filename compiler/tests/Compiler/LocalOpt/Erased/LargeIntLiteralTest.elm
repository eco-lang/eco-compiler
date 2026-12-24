module Compiler.LocalOpt.Erased.LargeIntLiteralTest exposing (suite)

{-| An integer literal has type `number`, and one of 2^63 or more has a value at `Float` that its
`Int` cannot give back: the `Int` is the digits modulo 2^64, so that of 2^63 is -2^63. These tests
check which of the two values the erased path (JavaScript output) emits. A wrong choice would
compile without complaint and give a wrong number.

The fixture is one module of small definitions, each holding one literal. It is canonicalized,
type checked with `Compiler.Compile.typeCheck`, which also finds the large literals used at `Int`,
and lowered with `Compiler.LocalOpt.Erased.Module.optimize`. The tests read the lowered body of
one definition each:

  - 2^63 annotated `Float`: an `Opt.Float` of 2^63.
  - 2^63 as an operand of `*` on a `Float`: the operand is an `Opt.Float` of 2^63.
  - 2^63 annotated `Int`: an `Opt.Int` of -2^63.
  - 2^63 with no annotation, so of type `number`: an `Opt.Float` of 2^63. The one JavaScript value
    serves every use of the definition.
  - 2^64 + 4096 annotated `Float`: an `Opt.Float` of that value, although its `Int` is the small
    number 4096.
  - 42 annotated `Float`: an `Opt.Int` of 42.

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


{-| The fixture module.
-}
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


small : Float
small =
    42


wrapsSmall : Float
wrapsSmall =
    18446744073709555712
"""


{-| Returns the lowered body of the fixture's top-level definition `name`.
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


{-| Parses a module, giving it the imports of a `Compiler.AST.SourceBuilder` module in place of its
own.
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


{-| Returns the expression of the `TrackedDefine` node named `name`, or an `Err` when there is none.
-}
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


{-| Passes when `accept` holds of the lowered body of the definition `name`. `description` says in
a failure what the body should have been.
-}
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


{-| Tells whether an expression is an `Opt.Float` of exactly `value`.
-}
isFloat : Float -> Opt.Expr -> Bool
isFloat value expr =
    case expr of
        Opt.Float _ v ->
            v == value

        _ ->
            False


{-| Tells whether an expression is an `Opt.Int` of `value`.
-}
isInt : Int -> Opt.Expr -> Bool
isInt value expr =
    case expr of
        Opt.Int _ v ->
            v == value

        _ ->
            False


{-| Tells whether an expression is a function whose body is a call with two arguments, the second
an `Opt.Float` of `value`.
-}
hasFloatArgument : Float -> Opt.Expr -> Bool
hasFloatArgument value expr =
    case expr of
        Opt.TrackedFunction _ (Opt.Call _ _ [ _, arg ]) ->
            isFloat value arg

        _ ->
            False


{-| The six tests the module docstring lists.
-}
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
        , Test.test "2^64 + 4096, whose Int wraps to 4096: the exact value" <|
            expectBody "wrapsSmall" (isFloat 1.8446744073709555712e19) "an Opt.Float of 2^64 + 4096"
        , Test.test "below 2^53: an Opt.Int whatever its type" <|
            expectBody "small" (isInt 42) "an Opt.Int of 42"
        ]
