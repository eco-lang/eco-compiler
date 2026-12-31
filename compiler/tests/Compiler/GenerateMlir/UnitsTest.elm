module Compiler.GenerateMlir.UnitsTest exposing (suite)

{-| A cached piece of generated code is found again only if the next build divides the program in
the same way. These tests check the division that `Compiler.GenerateMlir.Units` makes.

The fixture is `entries`: 300 specs of module `A` and one constant split off one of them, 3 specs of
module `B`, a record accessor and a constant hoisted from `B`. A _spec_ is one global at one type.

What the tests establish:

  - "bucketCount": the number of buckets for eight spec counts from 0 to 1025, on both sides of 256,
    512 and 1024.
  - "plan: units by home module, bucket and pools": `A` gets two buckets and `B` one, and each
    spec of `A` is in bucket 0 or 1. The accessor is in the synthetic pool and the hoisted constant
    in `B`'s unit. `A_a7_caf_$_7` is in the unit of `A_a7_$_7`. The units are in `UnitId`
    order, the specs of a unit in the order of their symbols, and the units hold as many specs as
    there are entries.
  - "plan: independent of SpecId order": the same specs registered in reverse order give the same
    units, with the same symbols in the same order.
  - "plan: hoisted constants do not divide their module": 400 more constants hoisted from `B` leave
    it with one bucket.
  - "plan: a spec made for a function of another module goes to that module": with an entry in
    `unitModules`, a spec of `B` is in a unit of `A` and counts for `A`, and so is the constant
    split off it.
  - "sortOps": three ops come back in the order of their `sym_name`s.

Among what is not tested: that a constant split off a spec is not counted among its module's specs
(`A` has two buckets either way), and the units that hold no specs.

-}

import Array
import Compiler.Elm.ModuleName as ModuleName
import Compiler.GenerateMlir.Units as Units
import Compiler.GenerateMlir.UnitsRun as UnitsRun
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Compiler.MonoOpt.CafHoistRun as CafHoistRun
import Dict
import Expect
import Mlir.Mlir exposing (MlirAttr(..), MlirOp)
import Mlir.Loc as Loc
import Test exposing (Test, describe, test)


{-| The tests listed in the module docstring.
-}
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
                    , \_ -> Expect.equal (Dict.get "B_hoist_$_9" unitsOf) (Just ( 0, "author/proj:B", 0 ))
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
        , test "plan: hoisted constants do not divide their module" <|
            \_ ->
                let
                    hoists =
                        List.map (\i -> ( Mono.Global (modu "B") (CafHoistRun.hoistPrefix ++ String.fromInt i), "B_hoist_$_" ++ String.fromInt i )) (List.range 100 499)
                in
                Dict.get "author/proj:B" (planOf (entries ++ hoists)).buckets
                    |> Expect.equal (Just 1)
        , test "plan: a spec made for a function of another module goes to that module" <|
            \_ ->
                let
                    es =
                        List.take 256 entries ++ [ ( Mono.Global (modu "B") "b", "B_b_$_1" ), ( Mono.Global (modu "B") "b_caf", "B_b_caf_$_1" ) ]

                    p =
                        planWith (Dict.fromList [ ( 256, modu "A" ), ( 257, modu "A" ) ]) es
                in
                Expect.all
                    [ \_ -> Expect.equal [ ( "author/proj:A", 2 ) ] (Dict.toList p.buckets)
                    , \_ -> Expect.equal (Units.unitOfSymbol p "B_b_$_1") (Units.unitOfSymbol p "B_b_caf_$_1")
                    , \_ -> Expect.equal (Units.unitOfSymbol p "B_b_$_1" |> (\( kind, name, _ ) -> ( kind, name ))) ( 0, "author/proj:A" )
                    ]
                    ()
        , test "sortOps" <|
            \_ ->
                [ op "b", op "a", op "c" ]
                    |> Units.sortOps
                    |> List.map Units.opSymbol
                    |> Expect.equal [ "a", "b", "c" ]
        ]


{-| The specs of the fixture, each a global and its symbol. `A_a7_caf_$_7` is named as a constant
that global optimization split off `A_a7_$_7`.
-}
entries : List ( Mono.Global, String )
entries =
    List.map (\i -> ( Mono.Global (modu "A") ("a" ++ String.fromInt i), "A_a" ++ String.fromInt i ++ "_$_" ++ String.fromInt i )) (List.range 0 299)
        ++ [ ( Mono.Global (modu "A") "a7_caf", "A_a7_caf_$_7" ) ]
        ++ List.map (\i -> ( Mono.Global (modu "B") ("b" ++ String.fromInt i), "B_b" ++ String.fromInt i ++ "_$_" ++ String.fromInt i )) (List.range 0 2)
        ++ [ ( Mono.Accessor "x", "accessor_x_$_1" )
           , ( Mono.Global (modu "B") (CafHoistRun.hoistPrefix ++ "0"), "B_hoist_$_9" )
           ]


{-| Returns the module `name` of the package `author/proj`.
-}
modu : String -> ModuleName.Canonical
modu name =
    ModuleName.Canonical ( "author", "proj" ) name


{-| Plans the specs `es`, which get their SpecIds in list order. Each has the type `Int` and an
extern node.
-}
planOf : List ( Mono.Global, String ) -> Units.Plan
planOf =
    planWith Dict.empty


{-| `planOf` with the given `unitModules`.
-}
planWith : Dict.Dict Mono.SpecId ModuleName.Canonical -> List ( Mono.Global, String ) -> Units.Plan
planWith unitModules es =
    let
        registry0 =
            List.foldl (\( g, sym ) reg -> Tuple.second (Registry.getOrCreateSpecId g Mono.MInt reg)) Registry.emptyRegistry es
    in
    UnitsRun.plan { registry0 | unitModules = unitModules, symbols = Array.fromList (List.map Tuple.second es) }
        (Array.fromList (List.map (\_ -> Just (Mono.MonoExtern Mono.MInt)) es))


{-| Returns the symbol of a planned spec, given the entries `es` that were planned.
-}
symbolOfSpec : List ( Mono.Global, String ) -> Int -> String
symbolOfSpec es i =
    Array.get i (Array.fromList (List.map Tuple.second es)) |> Maybe.withDefault "?"


{-| Returns the unit of each spec of the plan `p` by its symbol, given the entries `es` that were
planned.
-}
symbolUnits : List ( Mono.Global, String ) -> Units.Plan -> Dict.Dict String Units.UnitId
symbolUnits es p =
    List.foldl (\( u, specs ) acc -> List.foldl (\s a -> Dict.insert (symbolOfSpec es s) u a) acc specs) Dict.empty p.units


{-| Builds a `func.func` op with the `sym_name` `sym` and nothing in it.
-}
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
