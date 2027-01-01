module Compiler.IR.MonoTest exposing (suite)

{-| Tests for the relations between the type equalities, keys and maps of
`Compiler.IR.Mono`, which the compiler relies on and which no type error would
show to be broken.

One is that two types `Mono.eqLayout` calls equal get the same
`Mono.shallowLayoutKey`. `Compiler.MonoOpt.AbiCloning` files closure instances
in buckets keyed by such strings, and looks for an instance with the layout of
some calls in one bucket only. If the implication failed, it could miss a
matching instance.

`eqLayout` compares types ignoring the lambda-set annotations on their arrows
(and the hash a compound type can carry), and `shallowLayoutKey` writes the
outer levels of a type without those annotations, so the implication should
hold at every depth; it is checked at depth 4, AbiCloning's `fingerprintDepth`.

The types are fuzzed from a small universe, so that equal layouts are common:
the six scalar types, an `MVar` of one of two ids under either constraint,
lists, two- and three-element tuples, records over the field names `a`, `b` and
`c`, custom types named `X` or `Y` in one of two modules, and functions of one
or two parameters, each arrow carrying one of a few annotations.

What the tests establish:

  - A fuzzed type and the same type rebuilt with every arrow annotation
    replaced are `eqLayout`, and their keys at depth 4 are equal.

  - For two independently fuzzed types, either they are not `eqLayout` or their
    keys at depth 4 are equal.

  - `Mono.specKeyType` keeps a type's `Mono.toComparableMonoType` string, is
    its own representative, and two fuzzed types have `==` representatives
    exactly when their strings are equal. The record field names of the
    universe are single lower-case letters, so no two record types here share
    a string, the one conflation `specKeyType` does not map.

  - When `Mono.peelArgs` cuts a stage of a function type, the first or a later
    one, the result is `==` to the shorter stage built with `mFunction`.

  - For two independently fuzzed types, a spec-keyed map holding one finds the
    other exactly when `Mono.eqKeySpec` holds between them, and a layout-keyed
    map exactly when `Mono.eqKeyLayout` does. The maps look a type up by a
    normalized form of it, which must agree with those equalities.

  - A spec-keyed map lists its entries in insertion order. Replacing the value
    of a key already present keeps the key first stored and its place, and a key
    removed and inserted again goes last.

  - `Mono.monoTypesToElm` writes a type as Elm source does, with parentheses only
    where they are needed.

Among what is not tested: that types that are not `eqLayout` get different
keys, which the bucketing does not need and which `shallowLayoutKey` does not
promise; and the iteration order of a layout-keyed map.

-}

import Compiler.Core.Id as Id
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Dict
import Expect
import Fuzz exposing (Fuzzer)
import Hash
import Test exposing (Test)


{-| The tests of the layout keys, the spec-key representatives, the maps and
`peelArgs`.
-}
suite : Test
suite =
    Test.describe "Compiler.IR.Mono"
        [ eqLayoutKeys
        , eqLayoutVariables
        , elmText
        , specKeyTypes
        , mapKeys
        , Test.test "peelArgs rebuilds a cut stage with its own stored hash" <|
            \() ->
                let
                    set =
                        Mono.LSet [ 4 ]
                in
                Expect.equal
                    [ Mono.peelArgs 1 (Mono.mFunction set [ Mono.MInt, Mono.MFloat ] Mono.MString)
                    , Mono.peelArgs 2 (Mono.mFunction set [ Mono.MInt ] (Mono.mFunction (Mono.LTop 7) [ Mono.MChar, Mono.MFloat ] Mono.MString))
                    ]
                    [ Mono.mFunction set [ Mono.MFloat ] Mono.MString
                    , Mono.mFunction (Mono.LTop 7) [ Mono.MFloat ] Mono.MString
                    ]
        ]


{-| The test of `Mono.monoTypesToElm`.
-}
elmText : Test
elmText =
    let
        custom : String -> List Mono.MonoType -> Mono.MonoType
        custom =
            Mono.mCustom (ModuleName.Canonical ( "eco", "example" ) "Main")

        function : List Mono.MonoType -> Mono.MonoType -> Mono.MonoType
        function =
            Mono.mFunction Mono.topSynth
    in
    Test.test "monoTypesToElm writes Elm source, with the variables numbered in the order they come" <|
        \_ ->
            [ custom "Box" [ custom "Box" [ Mono.MString ], custom "Id" [], Mono.mList Mono.MInt ]
            , function [ function [ Mono.MInt ] Mono.MFloat, Mono.mList (function [ Mono.MChar ] Mono.MUnit) ] (function [ Mono.MInt ] Mono.MBool)
            , Mono.mRecord (Dict.fromList [ ( "a", Mono.mTuple (Mono.T2 Mono.MInt (custom "Id" [])) ), ( "b", Mono.MVar (Id.fromComparable 1099511627790) Mono.CEcoValue ) ])
            , function [ Mono.MVar (Id.fromComparable 12) Mono.CEcoValue ] (Mono.MVar (Id.fromComparable 1099511627790) Mono.CEcoValue)
            ]
                |> Mono.monoTypesToElm
                |> Expect.equal
                    [ "Main.Box (Main.Box String) Main.Id (List Int)"
                    , "(Int -> Float) -> List (Char -> ()) -> Int -> Bool"
                    , "{ a : ( Int, Main.Id ), b : a0 }"
                    , "a1 -> a0"
                    ]


{-| `eqLayout` types share their `shallowLayoutKey` at depth 4.
-}
eqLayoutKeys : Test
eqLayoutKeys =
    Test.describe "Mono.eqLayout implies equal shallowLayoutKey"
        [ Test.fuzz (Fuzz.pair (monoType 4) Fuzz.int) "re-annotated types share their key" <|
            \( t, seed ) ->
                let
                    u =
                        reannotate seed t
                in
                Expect.equal ( True, key t ) ( Mono.eqLayout t u, key u )
        , Test.fuzz (Fuzz.pair (monoType 2) (monoType 2)) "eqLayout types share their key" <|
            \( a, b ) ->
                if Mono.eqLayout a b then
                    Expect.equal (key a) (key b)

                else
                    Expect.pass
        ]


{-| `eqLayout` takes boxed type variables for the same whatever their ids, and no other leaves.
-}
eqLayoutVariables : Test
eqLayoutVariables =
    let
        first : Mono.Constraint -> Mono.MonoType
        first =
            Mono.MVar TypeIds.firstMVarId

        second : Mono.Constraint -> Mono.MonoType
        second =
            Mono.MVar (Id.succ TypeIds.firstMVarId)

        same : Mono.MonoType -> Mono.MonoType -> Bool
        same a b =
            Mono.eqLayout (Mono.mFunction Mono.topSynth [ Mono.mList a ] Mono.MInt) (Mono.mFunction Mono.topSynth [ Mono.mList b ] Mono.MInt)
    in
    Test.test "Mono.eqLayout ignores the id of a boxed type variable" <|
        \() ->
            [ same (first Mono.CEcoValue) (second Mono.CEcoValue)
            , same (first Mono.CNumber) (second Mono.CNumber)
            , same (first Mono.CEcoValue) (second Mono.CNumber)
            , same (first Mono.CNumber) Mono.MInt
            , same (first Mono.CEcoValue) Mono.MString
            ]
                |> Expect.equal [ True, False, False, False, False ]


{-| `specKeyType` representatives are `==` exactly when the spec-key strings are
equal.
-}
specKeyTypes : Test
specKeyTypes =
    Test.describe "Mono.specKeyType stands for toComparableMonoType"
        [ Test.fuzz (monoType 4) "a representative keeps the string and is its own representative" <|
            \t ->
                let
                    r =
                        Mono.specKeyType t
                in
                Expect.equal
                    ( Mono.toComparableMonoType r, Mono.specKeyType r == r, Mono.hashChild r == Mono.hashChild (Mono.specKeyType r) )
                    ( Mono.toComparableMonoType t, True, True )
        , Test.fuzz (Fuzz.pair (monoType 2) (monoType 2)) "representatives are equal exactly when the strings are" <|
            \( a, b ) ->
                Expect.equal
                    (Mono.hashChild (Mono.specKeyType a) == Mono.hashChild (Mono.specKeyType b))
                    (Mono.toComparableMonoType a == Mono.toComparableMonoType b)
        ]


{-| The `MonoType`-keyed maps match keys exactly as the key equalities do, and a
spec-keyed map lists its entries in insertion order.
-}
mapKeys : Test
mapKeys =
    Test.describe "MonoType-keyed maps"
        [ Test.fuzz (Fuzz.pair (monoType 2) (monoType 2)) "a spec-keyed map matches exactly the eqKeySpec types" <|
            \( a, b ) ->
                Expect.equal (Mono.eqKeySpec a b) (Mono.specMapGet b (Mono.specMapSingleton a ()) /= Nothing)
        , Test.fuzz (Fuzz.pair (monoType 2) (monoType 2)) "a layout-keyed map matches exactly the eqKeyLayout types" <|
            \( a, b ) ->
                Expect.equal (Mono.eqKeyLayout a b) (Mono.layoutMapMember b (Mono.layoutMapInsert a () Mono.layoutMapEmpty))
        , Test.test "iteration is in insertion order and a replaced key keeps its place" <|
            \() ->
                let
                    v0 =
                        Mono.MVar TypeIds.firstMVarId Mono.CEcoValue

                    v1 =
                        Mono.MVar (Id.succ TypeIds.firstMVarId) Mono.CEcoValue

                    f anno_ =
                        Mono.mFunction anno_ [ Mono.MInt ] Mono.MInt

                    m =
                        Mono.specMapEmpty
                            |> Mono.specMapInsert (Mono.mList Mono.MString) 1
                            |> Mono.specMapInsert (f Mono.topLegacy) 2
                            |> Mono.specMapInsert Mono.MUnit 3
                            |> Mono.specMapInsert v0 4
                            |> Mono.specMapInsert (f Mono.topPoison) 5
                            |> Mono.specMapInsert v1 6
                            |> Mono.specMapRemove Mono.MUnit
                            |> Mono.specMapInsert Mono.MUnit 7
                in
                Expect.equal
                    [ ( Mono.mList Mono.MString, 1 ), ( f Mono.topLegacy, 5 ), ( v0, 6 ), ( Mono.MUnit, 7 ) ]
                    (Mono.specMapToList m)
        ]


{-| Returns the `shallowLayoutKey` of a type at depth 4, the depth AbiCloning uses.
-}
key : Mono.MonoType -> String
key =
    Mono.shallowLayoutKey 4


{-| Produces a fuzzer for types from the universe of the module docstring, nested
at most `depth` levels.
-}
monoType : Int -> Fuzzer Mono.MonoType
monoType depth =
    if depth <= 0 then
        leaf

    else
        let
            sub =
                Fuzz.lazy (\_ -> monoType (depth - 1))
        in
        Fuzz.oneOf
            [ leaf
            , Fuzz.map Mono.mList sub
            , Fuzz.map2 (\a b -> Mono.mTuple (Mono.T2 a b)) sub sub
            , Fuzz.map3 (\a b c -> Mono.mTuple (Mono.T3 a b c)) sub sub sub
            , Fuzz.map Mono.mRecord (Fuzz.map Dict.fromList (Fuzz.list (Fuzz.pair fieldName sub)))
            , Fuzz.map3 Mono.mCustom home customName (Fuzz.list sub)
            , Fuzz.map3 Mono.mFunction anno (Fuzz.listOfLengthBetween 1 2 sub) sub
            ]


{-| The leaf types: the six scalars and four type variables.
-}
leaf : Fuzzer Mono.MonoType
leaf =
    Fuzz.oneOfValues
        [ Mono.MInt
        , Mono.MFloat
        , Mono.MBool
        , Mono.MChar
        , Mono.MString
        , Mono.MUnit
        , Mono.MVar TypeIds.firstMVarId Mono.CEcoValue
        , Mono.MVar TypeIds.firstMVarId Mono.CNumber
        , Mono.MVar (Id.succ TypeIds.firstMVarId) Mono.CEcoValue
        , Mono.MVar (Id.succ TypeIds.firstMVarId) Mono.CNumber
        ]


{-| Arrow annotations of all four forms: three `LTop`s with different provenance
codes, one `LVar`, two `LSet`s and two `LPartial`s.
-}
anno : Fuzzer Mono.LambdaSetAnno
anno =
    Fuzz.oneOfValues [ Mono.topLegacy, Mono.topPoison, Mono.LTop Mono.tkWiden, Mono.LVar 3, Mono.LSet [ 1 ], Mono.LSet [ 1, 2 ], Mono.LPartial [ 1 ], Mono.LPartial [ 2 ] ]


{-| The record field names.
-}
fieldName : Fuzzer String
fieldName =
    Fuzz.oneOfValues [ "a", "b", "c" ]


{-| The two modules a custom type may come from.
-}
home : Fuzzer ModuleName.Canonical
home =
    Fuzz.oneOfValues
        [ ModuleName.Canonical ( "author", "project" ) "M"
        , ModuleName.Canonical ( "author", "project" ) "N"
        ]


{-| The custom type names.
-}
customName : Fuzzer String
customName =
    Fuzz.oneOfValues [ "X", "Y" ]


{-| Returns `t` with every arrow annotation replaced by one chosen from `seed`
and the depth, rebuilt without the smart constructors.
-}
reannotate : Int -> Mono.MonoType -> Mono.MonoType
reannotate seed t =
    case t of
        Mono.MList inner ->
            Mono.MList (Mono.hashChild (reannotate (seed + 1) (Hash.value inner)))

        Mono.MTuple elems ->
            Mono.MTuple (Mono.tupleMap (\e -> Mono.hashChild (reannotate (seed + 1) (Hash.value e))) elems)

        Mono.MRecord fields ->
            Mono.MRecord (Dict.map (\_ ft -> Mono.hashChild (reannotate (seed + 1) (Hash.value ft))) fields)

        Mono.MCustom h n args ->
            Mono.MCustom h n (List.map (\a -> Mono.hashChild (reannotate (seed + 1) (Hash.value a))) args)

        Mono.MFunction _ args ret ->
            Mono.MFunction
                (if modBy 2 seed == 0 then
                    Mono.LSet [ seed ]

                 else
                    Mono.LVar seed
                )
                (List.map (\a -> Mono.hashChild (reannotate (seed + 1) (Hash.value a))) args)
                (Mono.hashChild (reannotate (seed + 1) (Hash.value ret)))

        _ ->
            t
