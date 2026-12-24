module Compiler.GenerateMlir.FunctionsScalarCafTest exposing (suite)

{-| Pins which top-level `Int` and `Float` values `Compiler.GenerateMlir.Functions`
memoises. Memoising too few makes a program repeat work, and memoising too many adds a
check where the value is cheaper to compute. Neither changes a result.

A top-level Int or Float is compiled to a function, its _thunk_. A memoised thunk
has the `eco.caf_memo` attribute and an `eco.global` slot for its value. A scalar
is memoised only when its body makes a call and references to it are not computed
in place, as `cafMemoQualifies` there says. Its slot is named `__eco_cafs$<thunk>`. The
prefix differs from the `__eco_caf$` of slots that hold an `!eco.value`, because a slot
with a raw number must not become a root of the garbage collector.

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

  - Under `Config.default`, `total` and `ratio` have one `__eco_cafs$` slot each, and
    `total` has no `__eco_caf$` slot. No slot is named after `lit`, a literal, or
    `folded`, whose references compute it in place. The thunks with the attribute are
    those of `total`, `ratio` and `testValue`, which makes calls too.
  - With `cafMemo.scalars` off, no `__eco_cafs$` slot is emitted.

Among what is not tested: `Char` values, and the value a memoised thunk returns.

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


{-| The two tests, with scalar memoisation on and off.
-}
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


{-| Compiles `program` under `cfg` and applies `check` to its MLIR module. Fails when
compilation gives an error.
-}
withMlir : Config.EcoConfig -> (MlirModule -> Expectation) -> Expectation
withMlir cfg check =
    case runToMlirWith cfg program of
        Err err ->
            Expect.fail ("Compilation failed: " ++ err)

        Ok { mlirModule } ->
            check mlirModule


{-| Returns the `sym_name` of every `eco.global` in the module.
-}
slotNames : MlirModule -> List String
slotNames mlirModule =
    findOpsNamed "eco.global" mlirModule
        |> List.filterMap (getStringAttr "sym_name")


{-| Returns whether `slot` is the slot, under `prefix`, of a thunk of the value `name`,
whose symbol is `Test_<name>_$_` and a suffix.
-}
isSlotOf : String -> String -> String -> Bool
isSlotOf prefix name slot =
    String.startsWith (prefix ++ "Test_" ++ name ++ "_$_") slot


{-| Returns the names of the `func.func`s that carry `eco.caf_memo`, each cut before
its `_$_`.
-}
memoisedThunks : MlirModule -> List String
memoisedThunks mlirModule =
    findOpsNamed "func.func" mlirModule
        |> List.filter (\op -> Dict.member "eco.caf_memo" op.attrs)
        |> List.filterMap (getStringAttr "sym_name")
        |> List.map (\n -> List.head (String.split "_$_" n) |> Maybe.withDefault n)


{-| The program that the module docstring shows, as the module `Test`.
-}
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
