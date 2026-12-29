module Compiler.IR.Canonical.TypeInternTest exposing (suite)

{-| Tests for `Compiler.IR.Canonical.TypeIntern`, which hash-conses a module's types bottom-up so that the
type table can find a type's row by its interned id. If two types the table must keep apart got one id,
the table would merge them and a cached artifact would decode to the wrong types; if equal types got two
ids, the table would hold duplicate rows and its bytes would change.

The tests establish:

  - Merging: a type interned twice, the second time as a separately built copy, gets one id and adds no
    row; the same holds for 100 types from a fuzzer.
  - Keeping apart (the negative controls): each of seven `==`-distinct pairs gets two ids. The pairs are
    arrows with `NoArrow` and with `Arrow`, which the type table writes as the same slot number, arrows
    with `SolverRoot 0` and `SolverRoot 7`, an alias with a `Holey` and with a `Filled` body, one-field
    records with field index 0 and 1, an empty closed record and one extending `r`, tuples of two and
    three elements, and types that differ only in their home package's author.
  - Bottom-up: interning `Int -> List Int` gives `Int`, `List Int` and the arrow ids 0 to 2, and the
    arrow's row refers to its children by those ids.

Among what is not tested: the `Interned` interner itself (`test/eco-system/src/InternedTest.elm`).

-}

import Compiler.Core.Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Canonical.TypeIntern as TypeIntern
import Dict
import Expect
import Fuzz exposing (Fuzzer)
import Test exposing (Test)


home : ModuleName.Canonical
home =
    ModuleName.Canonical ( "elm", "core" ) "Basics"


{-| A fresh `Int` each call, so that two calls give equal types that are different objects.
-}
int : () -> Can.Type Name
int () =
    Can.TType (ModuleName.Canonical ( String.fromList [ 'e', 'l', 'm' ], "core" ) "Basics") "Int" []


listOf : Can.Type Name -> Can.Type Name
listOf t =
    Can.TType (ModuleName.Canonical ( "elm", "core" ) "List") "List" [ t ]


{-| Returns the ids of `ts`, interned in order into one interner, and the interner.
-}
internAll : List (Can.Type Name) -> ( List Int, TypeIntern.Types )
internAll ts =
    List.foldl
        (\t ( acc, types ) ->
            let
                ( i, types1 ) =
                    TypeIntern.internType t types
            in
            ( acc ++ [ i ], types1 )
        )
        ( [], TypeIntern.emptyTypes )
        ts


{-| Expects `a` and `b` to get different ids.
-}
apart : Can.Type Name -> Can.Type Name -> Expect.Expectation
apart a b =
    case internAll [ a, b ] of
        ( [ ia, ib ], _ ) ->
            Expect.notEqual ia ib

        _ ->
            Expect.fail "two ids expected"


fieldRecord : Int -> Maybe Name -> Can.Type Name
fieldRecord index ext =
    Can.TRecord (Dict.fromList [ ( "x", Can.FieldType index (int ()) ) ]) ext


typeFuzzer : Int -> Fuzzer (Can.Type Name)
typeFuzzer depth =
    let
        leaf =
            Fuzz.oneOf [ Fuzz.map Can.TVar (Fuzz.oneOfValues [ "a", "b", "c" ]), Fuzz.constant Can.TUnit, Fuzz.constant (int ()) ]
    in
    if depth <= 0 then
        leaf

    else
        let
            sub =
                typeFuzzer (depth - 1)
        in
        Fuzz.oneOf
            [ leaf
            , Fuzz.map3 (\s -> Can.TLambda (TypeIds.SolverRoot s)) (Fuzz.intRange 0 3) sub sub
            , Fuzz.map (\args -> Can.TType home "T" args) (Fuzz.listOfLengthBetween 0 2 sub)
            , Fuzz.map2 (\i ft -> Can.TRecord (Dict.fromList [ ( "f", Can.FieldType i ft ) ]) Nothing) (Fuzz.intRange 0 3) sub
            , Fuzz.map3 Can.TTuple sub sub (Fuzz.maybe sub)
            , Fuzz.map2 (\body holey -> Can.TAlias home "A" [ ( "a", body ) ] (if holey then Can.Holey body else Can.Filled body)) sub Fuzz.bool
            ]


suite : Test
suite =
    Test.describe "Compiler.IR.Canonical.TypeIntern"
        [ Test.describe "merging"
            [ Test.test "a separately built copy gets the same id and adds no row" <|
                \_ ->
                    let
                        ( ids, types ) =
                            internAll [ Can.TLambda TypeIds.NoArrow (int ()) (listOf (int ())), Can.TLambda TypeIds.NoArrow (int ()) (listOf (int ())) ]
                    in
                    Expect.equal ( ids, TypeIntern.size types ) ( [ 2, 2 ], 3 )
            , Test.fuzz (Fuzz.listOfLengthBetween 1 100 (typeFuzzer 3)) "interning every type again changes nothing" <|
                \ts ->
                    let
                        ( ids, types ) =
                            internAll ts

                        ( again, types2 ) =
                            List.foldl (\t ( acc, tt ) -> let ( i, tt1 ) = TypeIntern.internType t tt in ( acc ++ [ i ], tt1 )) ( [], types ) ts
                    in
                    Expect.equal ( again, TypeIntern.size types2 ) ( ids, TypeIntern.size types )
            , Test.fuzz (Fuzz.pair (typeFuzzer 3) (typeFuzzer 3)) "two types get one id exactly when they are ==" <|
                \( a, b ) ->
                    case internAll [ a, b ] of
                        ( [ ia, ib ], _ ) ->
                            Expect.equal (ia == ib) (a == b)

                        _ ->
                            Expect.fail "two ids expected"
            ]
        , Test.describe "keeping apart"
            [ Test.test "NoArrow and Arrow slots" <|
                \_ -> apart (Can.TLambda TypeIds.NoArrow (int ()) (int ())) (Can.TLambda (TypeIds.Arrow TypeIds.firstArrowId) (int ()) (int ()))
            , Test.test "SolverRoot 0 and SolverRoot 7" <|
                \_ -> apart (Can.TLambda (TypeIds.SolverRoot 0) (int ()) (int ())) (Can.TLambda (TypeIds.SolverRoot 7) (int ()) (int ()))
            , Test.test "Holey and Filled alias bodies" <|
                \_ -> apart (Can.TAlias home "A" [] (Can.Holey (int ()))) (Can.TAlias home "A" [] (Can.Filled (int ())))
            , Test.test "field index 0 and 1" <|
                \_ -> apart (fieldRecord 0 Nothing) (fieldRecord 1 Nothing)
            , Test.test "closed and extensible empty records" <|
                \_ -> apart (Can.TRecord Dict.empty Nothing) (Can.TRecord Dict.empty (Just "r"))
            , Test.test "tuples of two and three" <|
                \_ -> apart (Can.TTuple (int ()) (int ()) Nothing) (Can.TTuple (int ()) (int ()) (Just (int ())))
            , Test.test "home package author" <|
                \_ -> apart (int ()) (Can.TType (ModuleName.Canonical ( "eco", "core" ) "Basics") "Int" [])
            ]
        , Test.test "bottom-up: children first, the row refers to their ids" <|
            \_ ->
                let
                    ( ids, types ) =
                        internAll [ Can.TLambda TypeIds.NoArrow (int ()) (listOf (int ())) ]
                in
                Expect.equal
                    ( ids, TypeIntern.row 2 types, TypeIntern.row 1 types )
                    ( [ 2 ]
                    , Just (TypeIntern.RLambda TypeIds.NoArrow 0 1)
                    , Just (TypeIntern.RType (ModuleName.Canonical ( "elm", "core" ) "List") "List" [ 0 ])
                    )
        ]
