module Compiler.IR.MonoTest exposing (suite)

{-| Tests for `Compiler.IR.Mono`. Mostly, that two types `Compiler.IR.Mono.eqLayout` calls equal always get the
same `Mono.shallowLayoutKey`. `Compiler.MonoOpt.AbiCloning` files each layout
group of a member's closure instances in a bucket keyed by such a key, so a call
site whose type matches a group's representative under `eqLayout` must look in
that group's bucket; if the implication failed, a site could miss a matching
group and be declined, or stamped with a later group's code.

`eqLayout` compares types ignoring the lambda-set annotations on their arrows
(and the hash every compound type carries), and `shallowLayoutKey` writes the
outer levels of a type without those annotations, so the implication should
hold at every depth; it is checked at depth 4, AbiCloning's `fingerprintDepth`.

The types are fuzzed from a small universe, so that equal layouts are common:
the six scalar types, an `MVar` of one of two ids under either constraint,
lists, two- and three-element tuples, records over the field names `a`, `b` and
`c`, custom types named `X` or `Y` in one of two modules, and functions of one
or two parameters, each arrow carrying one of a few annotations.

What the tests establish:

  - A fuzzed type and the same type with every arrow annotation and every hash
    replaced are `eqLayout`, and their keys at depth 4 are equal.
  - For two independently fuzzed types, either they are not `eqLayout` or their
    keys at depth 4 are equal.

  - `Mono.peelArgs` rebuilds a stage it cuts with `mFunction`, so its result is
    `==` to the shorter stage built directly, stored hash included.

Among what is not tested: that types that are not `eqLayout` get different
keys, which the bucketing does not need and which fails by design below the
cut.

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


{-| The two properties the module docstring lists.
-}
suite : Test
suite =
    Test.describe "Compiler.IR.Mono"
        [ eqLayoutKeys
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


{-| The key AbiCloning buckets by, at its depth of 4.
-}
key : Mono.MonoType -> String
key =
    Mono.shallowLayoutKey 4


{-| Types from the universe of the module docstring, nested at most `depth`
levels.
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


{-| A few arrow annotations of each form.
-}
anno : Fuzzer Mono.LambdaSetAnno
anno =
    Fuzz.oneOfValues [ Mono.topLegacy, Mono.LVar 3, Mono.LSet [ 1 ], Mono.LSet [ 1, 2 ], Mono.LPartial [ 2 ] ]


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
and the depth, and every compound type's hash replaced by `seed`.
-}
reannotate : Int -> Mono.MonoType -> Mono.MonoType
reannotate seed t =
    case t of
        Mono.MList _ inner ->
            Mono.MList seed (Mono.hashChild (reannotate (seed + 1) (Hash.value inner)))

        Mono.MTuple _ elems ->
            Mono.MTuple seed (Mono.tupleMap (\e -> Mono.hashChild (reannotate (seed + 1) (Hash.value e))) elems)

        Mono.MRecord _ fields ->
            Mono.MRecord seed (Dict.map (\_ ft -> Mono.hashChild (reannotate (seed + 1) (Hash.value ft))) fields)

        Mono.MCustom _ h n args ->
            Mono.MCustom seed h n (List.map (\a -> Mono.hashChild (reannotate (seed + 1) (Hash.value a))) args)

        Mono.MFunction _ _ args ret ->
            Mono.MFunction seed
                (if modBy 2 seed == 0 then
                    Mono.LSet [ seed ]

                 else
                    Mono.LVar seed
                )
                (List.map (\a -> Mono.hashChild (reannotate (seed + 1) (Hash.value a))) args)
                (Mono.hashChild (reannotate (seed + 1) (Hash.value ret)))

        _ ->
            t
