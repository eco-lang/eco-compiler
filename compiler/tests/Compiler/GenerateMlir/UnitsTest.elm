module Compiler.GenerateMlir.UnitsTest exposing (suite)

{-| Tests the output units of `Compiler.GenerateMlir.Units`
(plans/incremental-front-end-04-mlir-fragment-cache.md, step C1).

What the tests establish:

  - "bucketCount": the least power of two `k` with `k * 256` at least the
    module's spec count.
  - "plan: units by home module, bucket and pools": 300 specs of one module get
    two buckets, three of another one; a record accessor goes to the synthetic
    pool, a hoisted constant to the hoist pool; a GO CAF (`X_caf_$_H`) goes with
    its owner `X_$_H` and is not counted; units come in `UnitId` order and
    each unit's specs in symbol order.
  - "plan: independent of SpecId order": the same specs registered in reverse
    order give the same units, with the same symbols in the same order.
  - "sortOps": a unit's ops sorted by `sym_name`.

-}

import Array
import Compiler.Elm.ModuleName as ModuleName
import Compiler.GenerateMlir.Units as Units
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Dict
import Expect
import Mlir.Mlir exposing (MlirAttr(..), MlirOp)
import Mlir.Loc as Loc
import Test exposing (Test, describe, test)


suite : Test
suite =
    describe "Compiler.GenerateMlir.Units"
        [ test "bucketCount" <|
            \_ ->
                List.map Units.bucketCount [ 0, 1, 256, 257, 512, 513, 1024, 1025 ]
                    |> Expect.equal [ 1, 1, 1, 2, 2, 4, 4, 8 ]
        , test "plan: units by home module, bucket and pools" <|
            \_ ->
                let
                    p =
                        planOf entries

                    unitsOf =
                        symbolUnits entries p
                in
                Expect.all
                    [ \_ -> Expect.equal [ ( "author/proj:A", 2 ), ( "author/proj:B", 1 ) ] (Dict.toList p.buckets)
                    , \_ -> Expect.equal (Maybe.map (\( k, n, _ ) -> ( k, n )) (Dict.get "accessor_x_$_1" unitsOf)) (Just ( 1, "synthetic" ))
                    , \_ -> Expect.equal (Maybe.map (\( k, n, _ ) -> ( k, n )) (Dict.get "CafHoist_hoist_$_9" unitsOf)) (Just ( 2, "hoisted" ))
                    , \_ -> Expect.equal (Dict.get "A_a7_$_7" unitsOf) (Dict.get "A_a7_caf_$_7" unitsOf)
                    , \_ -> Expect.equal True (List.all (\( k, n, b ) -> k /= 0 || n /= "author/proj:A" || (b == 0 || b == 1)) (Dict.values unitsOf))
                    , \_ ->
                        let
                            ids =
                                List.map Tuple.first p.units
                        in
                        Expect.equal (List.sort ids) ids
                    , \_ ->
                        p.units
                            |> List.all (\( _, specs ) -> let syms = List.map (symbolOfSpec entries) specs in List.sort syms == syms)
                            |> Expect.equal True
                    , \_ -> Expect.equal (List.length entries) (List.sum (List.map (Tuple.second >> List.length) p.units))
                    ]
                    ()
        , test "plan: independent of SpecId order" <|
            \_ ->
                let
                    reversed =
                        List.reverse entries

                    flat es =
                        planOf es
                            |> .units
                            |> List.map (\( u, specs ) -> ( u, List.map (symbolOfSpec es) specs ))
                in
                Expect.equal (flat entries) (flat reversed)
        , test "sortOps" <|
            \_ ->
                [ op "b", op "a", op "c" ]
                    |> Units.sortOps
                    |> List.map Units.opSymbol
                    |> Expect.equal [ "a", "b", "c" ]
        ]


{-| Specs as (global, symbol): 300 of module A (one with a GO CAF), 3 of B,
an accessor and a hoisted constant.
-}
entries : List ( Mono.Global, String )
entries =
    List.map (\i -> ( Mono.Global (modu "A") ("a" ++ String.fromInt i), "A_a" ++ String.fromInt i ++ "_$_" ++ String.fromInt i )) (List.range 0 299)
        ++ [ ( Mono.Global (modu "A") "a7_caf", "A_a7_caf_$_7" ) ]
        ++ List.map (\i -> ( Mono.Global (modu "B") ("b" ++ String.fromInt i), "B_b" ++ String.fromInt i ++ "_$_" ++ String.fromInt i )) (List.range 0 2)
        ++ [ ( Mono.Accessor "x", "accessor_x_$_1" )
           , ( Mono.Global (ModuleName.Canonical ( "eco", "hoisted" ) "CafHoist") "hoist", "CafHoist_hoist_$_9" )
           ]


modu : String -> ModuleName.Canonical
modu name =
    ModuleName.Canonical ( "author", "proj" ) name


planOf : List ( Mono.Global, String ) -> Units.Plan
planOf es =
    let
        registry0 =
            List.foldl (\( g, sym ) reg -> Tuple.second (Registry.getOrCreateSpecId g Mono.MInt reg)) Registry.emptyRegistry es
    in
    Units.plan { registry0 | symbols = Array.fromList (List.map Tuple.second es) }
        (Array.fromList (List.map (\_ -> Just (Mono.MonoExtern Mono.MInt)) es))


symbolOfSpec : List ( Mono.Global, String ) -> ( Int, Mono.MonoNode ) -> String
symbolOfSpec es ( i, _ ) =
    Array.get i (Array.fromList (List.map Tuple.second es)) |> Maybe.withDefault "?"


symbolUnits : List ( Mono.Global, String ) -> Units.Plan -> Dict.Dict String Units.UnitId
symbolUnits es p =
    List.foldl (\( u, specs ) acc -> List.foldl (\s a -> Dict.insert (symbolOfSpec es s) u a) acc specs) Dict.empty p.units


op : String -> MlirOp
op sym =
    { name = "func.func"
    , id = ""
    , operands = []
    , results = []
    , attrs = Dict.fromList [ ( "sym_name", StringAttr sym ) ]
    , regions = []
    , isTerminator = False
    , loc = Loc.unknown
    , successors = []
    }
