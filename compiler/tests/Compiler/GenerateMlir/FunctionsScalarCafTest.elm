module Compiler.GenerateMlir.FunctionsScalarCafTest exposing (suite)

{-| Pins which top-level `Int` and `Float` values `Compiler.GenerateMlir.Functions`
memoises (CGEN\_068 scalar CAFs, plans/eco-0.3.0-elm-exp-issue-fixes.md F6).

A scalar value is memoised only when its body makes a call that references do
not compute in place: its thunk gets the `eco.caf_memo` attribute and an
`eco.global` slot named `__eco_cafs$<thunk>`, a prefix distinct from the
`__eco_caf$` of `!eco.value` slots so that no root registration sees it
(HEAP\_035). A literal is never memoised, nor is a constant that CGEN\_082
folds into its references.

The program, compiled with `TestLogic.TestPipeline.runToMlirWith`:

    count : Int -> Int
    count n =
        if n < 1 then 0 else 1 + count (n - 1)

    total : Int
    total =
        count 5

    ratio : Float
    ratio =
        toFloat (count 3)

    lit : Int
    lit =
        7

    folded : Int
    folded =
        2 * 3

    testValue : Float
    testValue =
        toFloat (total + total + lit + folded) + ratio

The tests:

  - Under `Config.default`, `total` and `ratio` have a `__eco_cafs$` slot, and
    their thunks the attribute; no slot of either prefix names `lit` or
    `folded`. The thunks with the attribute are exactly those of `total`,
    `ratio` and `testValue` (a `Float` whose body calls `toFloat` and the
    other thunks; the pipeline's `main` uses it).
  - With `cafMemo.scalars` off, no `__eco_cafs$` slot is emitted.

-}

import Compiler.AST.SourceBuilder
    exposing
        ( TypedDef
        , binopsExpr
        , callExpr
        , ifExpr
        , intExpr
        , makeModuleWithTypedDefsUnionsAliases
        , pVar
        , tLambda
        , tType
        , varExpr
        )
import Compiler.Config as Config
import Compiler.IR.Source as Src
import Dict
import Expect exposing (Expectation)
import Mlir.Mlir exposing (MlirModule)
import Test exposing (Test)
import TestLogic.Generate.CodeGen.Invariants exposing (findOpsNamed, getStringAttr)
import TestLogic.TestPipeline exposing (runToMlirWith)


suite : Test
suite =
    Test.describe "scalar CAF memoisation (CGEN_068, HEAP_035)"
        [ Test.test "a call-bodied Int and Float get a __eco_cafs$ slot; a literal and a folded constant none" <|
            \_ ->
                withMlir Config.default
                    (\mlirModule ->
                        let
                            slots =
                                slotNames mlirModule
                        in
                        Expect.all
                            [ \_ -> Expect.equal [ True ] (List.map (always True) (List.filter (isSlotOf "__eco_cafs$" "total") slots))
                            , \_ -> Expect.equal [ True ] (List.map (always True) (List.filter (isSlotOf "__eco_cafs$" "ratio") slots))
                            , \_ -> Expect.equal [] (List.filter (\s -> String.contains "_lit_" s || String.contains "_folded_" s) slots)
                            , \_ -> Expect.equal [] (List.filter (isSlotOf "__eco_caf$" "total") slots)
                            , \_ -> Expect.equal [ "Test_ratio", "Test_testValue", "Test_total" ] (List.sort (memoisedThunks mlirModule))
                            ]
                            ()
                    )
        , Test.test "cafMemo.scalars off emits no __eco_cafs$ slot" <|
            \_ ->
                let
                    cfg =
                        Config.default

                    cafMemo =
                        cfg.cafMemo
                in
                withMlir { cfg | cafMemo = { cafMemo | scalars = False } }
                    (\mlirModule ->
                        slotNames mlirModule
                            |> List.filter (String.startsWith "__eco_cafs$")
                            |> Expect.equal []
                    )
        ]


withMlir : Config.EcoConfig -> (MlirModule -> Expectation) -> Expectation
withMlir cfg check =
    case runToMlirWith cfg program of
        Err err ->
            Expect.fail ("Compilation failed: " ++ err)

        Ok { mlirModule } ->
            check mlirModule


{-| The `sym_name` of every `eco.global` in the module.
-}
slotNames : MlirModule -> List String
slotNames mlirModule =
    findOpsNamed "eco.global" mlirModule
        |> List.filterMap (getStringAttr "sym_name")


{-| Whether `slot` is the slot, under `prefix`, of a thunk of the value `name`
(`Test_<name>_$_<specId>`).
-}
isSlotOf : String -> String -> String -> Bool
isSlotOf prefix name slot =
    String.startsWith (prefix ++ "Test_" ++ name ++ "_$_") slot


{-| The names, without their `_$_<specId>` suffix, of the `func.func`s that
carry `eco.caf_memo`.
-}
memoisedThunks : MlirModule -> List String
memoisedThunks mlirModule =
    findOpsNamed "func.func" mlirModule
        |> List.filter (\op -> Dict.member "eco.caf_memo" op.attrs)
        |> List.filterMap (getStringAttr "sym_name")
        |> List.map (\n -> List.head (String.split "_$_" n) |> Maybe.withDefault n)


program : Src.Module
program =
    let
        countDef : TypedDef
        countDef =
            { name = "count"
            , args = [ pVar "n" ]
            , tipe = tLambda (tType "Int" []) (tType "Int" [])
            , body =
                ifExpr (binopsExpr [ ( varExpr "n", "<" ) ] (intExpr 1))
                    (intExpr 0)
                    (binopsExpr [ ( intExpr 1, "+" ) ]
                        (callExpr (varExpr "count") [ binopsExpr [ ( varExpr "n", "-" ) ] (intExpr 1) ])
                    )
            }

        value : String -> String -> Src.Expr -> TypedDef
        value name tipe body =
            { name = name, args = [], tipe = tType tipe [], body = body }
    in
    makeModuleWithTypedDefsUnionsAliases "Test"
        [ countDef
        , value "total" "Int" (callExpr (varExpr "count") [ intExpr 5 ])
        , value "ratio" "Float" (callExpr (varExpr "toFloat") [ callExpr (varExpr "count") [ intExpr 3 ] ])
        , value "lit" "Int" (intExpr 7)
        , value "folded" "Int" (binopsExpr [ ( intExpr 2, "*" ) ] (intExpr 3))
        , value "testValue"
            "Float"
            (binopsExpr
                [ ( callExpr (varExpr "toFloat")
                        [ binopsExpr
                            [ ( varExpr "total", "+" ), ( varExpr "total", "+" ), ( varExpr "lit", "+" ) ]
                            (varExpr "folded")
                        ]
                  , "+"
                  )
                ]
                (varExpr "ratio")
            )
        ]
        []
        []
