module Compiler.GenerateJs.InfiniteFloatLiteralTest exposing (suite)

{-| A Float literal too large for a 64-bit float, such as `1e400`, is infinite, and
the JavaScript for it is the identifier `Infinity`. Other whole Floats are
usually written with a trailing `.0`, and `Infinity.0` is not JavaScript: a program
containing it does not load.

The fixture is a module defining `1e400` and `-1e400`. It is parsed,
canonicalized, type checked and optimized by the erased path that JavaScript
output uses (`Compiler.LocalOpt.Erased.Module.optimize`), and its definitions are
generated with `Compiler.GenerateJs.Expression.generate`. The test checks that
none of the generated texts contains `Infinity.0`.

`Compiler.GenerateJs.ExpressionTest` checks the same of an `Opt.Float` built by
hand.

-}

import Compiler.AST.SourceBuilder exposing (makeModule, unitExpr)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.GenerateJs.Builder as JS
import Compiler.GenerateJs.Expression as Expr
import Compiler.GenerateJs.Mode as Mode
import Compiler.IR.Optimized as Opt
import Compiler.IR.Source as Src
import Compiler.LocalOpt.Erased.Module as ErasedOptimize
import Compiler.LocalOpt.Erased.Names as ErasedNames
import Compiler.Parse.Module as M
import Compiler.Reporting.Result as RResult
import Data.Map
import Expect
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| The one test, on both literals.
-}
suite : Test
suite =
    Test.describe "JS backend: infinite Float literal from source"
        [ Test.test "1e400 and -1e400 are not emitted as Infinity.0" <|
            \_ ->
                case generatedDefinitions source of
                    Err msg ->
                        Expect.fail msg

                    Ok js ->
                        List.filter (String.contains "Infinity.0") js
                            |> Expect.equal []
        ]


{-| The Elm source of the fixture.
-}
source : String
source =
    """module Test exposing (..)


big : Float
big =
    1e400


small : Float
small =
    -1e400
"""


{-| Returns the module that `src` parses to, with its imports replaced by those
`makeModule` gives, which the test pipeline's mock interfaces cover.
-}
parse : String -> Result String Src.Module
parse src =
    case M.fromByteString M.Application src of
        Ok (Src.Module m) ->
            let
                (Src.Module template) =
                    makeModule "unused" unitExpr
            in
            Ok (Src.Module { m | imports = template.imports })

        Err _ ->
            Err "fixture failed to parse"


{-| Returns the JavaScript of each `Define` and `TrackedDefine` node of the module
that `src` optimizes to, or the stage that failed.
-}
generatedDefinitions : String -> Result String (List String)
generatedDefinitions src =
    parse src
        |> Result.andThen Pipeline.runToTypeCheck
        |> Result.andThen
            (\{ canonical, annotations } ->
                case RResult.run (ErasedOptimize.optimize annotations ErasedNames.emptyEnv canonical) of
                    Ok (Opt.LocalGraph _ nodes _) ->
                        Ok (List.filterMap renderNode (Data.Map.values nodes))

                    Err _ ->
                        Err "optimization failed"
            )


{-| Returns the JavaScript of a definition, and `Nothing` for any other kind of
node.
-}
renderNode : Opt.Node -> Maybe String
renderNode node =
    case node of
        Opt.Define expr _ ->
            Just (render expr)

        Opt.TrackedDefine _ expr _ ->
            Just (render expr)

        _ ->
            Nothing


{-| Returns the JavaScript of `expr`, generated in dev mode.
-}
render : Opt.Expr -> String
render expr =
    let
        (JS.Builder b) =
            JS.exprToBuilder (Expr.codeToExpr (Expr.generate (Mode.Dev Nothing) home expr)) (JS.emptyBuilder 1)
    in
    b.revBuilders


{-| The name of the module that `render` generates expressions in.
-}
home : ModuleName.Canonical
home =
    ModuleName.Canonical Pkg.dummyName "Test"
