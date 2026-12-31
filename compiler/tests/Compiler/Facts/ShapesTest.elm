module Compiler.Facts.ShapesTest exposing (suite)

{-| Tests of the keys of types (`Compiler.Facts.Shapes`) against the comparison that they stand in for, `Mono.eqLayout`. Where global optimization would
take two types for the same, their keys must fit. Two known keys that are the same must be of types that are.
-}

import Array exposing (Array)
import Compiler.Core.Id as Id
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Facts.Hashes as Hashes
import Compiler.Facts.Parts exposing (Name)
import Compiler.Facts.Rows as Rows
import Compiler.Facts.Shapes as Shapes
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Compiler.Monomorphize.Solver.Engine as Engine
import Compiler.Monomorphize.Solver.SpecCodec as Codec exposing (Row)
import Dict
import Expect
import Fuzz exposing (Fuzzer)
import Hash
import Test exposing (Test, describe, fuzz, test)


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Compiler.Facts.Shapes"
        [ fuzz (Fuzz.pair (function 2) otherwise) "the same type with other annotations and variables" <|
            \( a, change ) -> agrees a (change a)
        , fuzz (Fuzz.pair (function 1) (function 1)) "two types" <|
            \( a, b ) -> agrees a b
        , test "what is held is left out" <|
            \() ->
                keys 1 [] [ takes [ Mono.MString, Mono.MInt ] Mono.MInt, takes [ takes [ Mono.MInt ] Mono.MInt, Mono.MInt ] Mono.MInt, takes [ Mono.MInt ] Mono.MInt ]
                    |> List.map2 (==) (keys 0 [] [ takes [ Mono.MInt ] Mono.MInt, takes [ Mono.MInt ] Mono.MInt, takes [ Mono.MInt ] Mono.MInt ])
                    |> Expect.equal [ True, True, False ]
        , test "a type that is erased is what is left of it" <|
            \() ->
                keys 0
                    [ ( wrap Mono.MInt, Mono.MInt ), ( wrap Mono.MString, takes [ Mono.MInt ] Mono.MInt ) ]
                    [ takes [ wrap Mono.MInt ] Mono.MInt
                    , takes [ Mono.mList (wrap Mono.MInt) ] Mono.MInt
                    , takes [ wrap Mono.MString ] Mono.MInt
                    , takes [ wrap (takes [ Mono.MInt ] Mono.MInt) ] Mono.MInt
                    , takes [ wrap Mono.MUnit ] Mono.MInt
                    ]
                    |> Expect.equal
                        (List.map2 Maybe.withDefault
                            [ Nothing, Nothing, Just Shapes.anyKey, Just Shapes.anyKey, Nothing ]
                            (List.map (Maybe.map Just)
                                (keys 0 [] [ takes [ Mono.MInt ] Mono.MInt, takes [ Mono.mList Mono.MInt ] Mono.MInt ]
                                    ++ [ Nothing, Nothing ]
                                    ++ keys 0 [] [ takes [ wrap Mono.MUnit ] Mono.MInt ]
                                )
                            )
                        )
        ]


agrees : Mono.MonoType -> Mono.MonoType -> Expect.Expectation
agrees a b =
    case keys 0 [] [ a, b ] of
        [ Just x, Just y ] ->
            if x == Shapes.anyKey || y == Shapes.anyKey then
                Expect.pass

            else
                Expect.equal (Mono.eqLayout (flat a) (flat b)) (x == y)

        found ->
            -- No key is only for a type that passes functions.
            List.map2 (\key tipe -> key /= Nothing || List.length (Mono.arrowAnnosInOrder tipe) > stages tipe) found [ a, b ]
                |> Expect.equal [ True, True ]


{-| The keys of types when `held` arguments are given. `erased` has types with what is left of each.
-}
keys : Int -> List ( Mono.MonoType, Mono.MonoType ) -> List Mono.MonoType -> List (Maybe Name)
keys held erased types =
    let
        ( rows, tables ) =
            List.foldl
                (\tipe ( acc, t ) -> Codec.filingRow (Rows.context (Dict.fromList [ ( 1, 77 ), ( 2, 78 ) ]) Registry.emptyRegistry) tipe t |> Tuple.mapFirst (\row -> row :: acc))
                ( [], Codec.emptyTables Engine.disabledMonoKeys )
                (List.map Tuple.first erased ++ List.map Tuple.second erased ++ types)
                |> Tuple.mapFirst List.reverse

        table : Array Row
        table =
            Array.fromList (List.reverse tables.rows)

        digests : { strings : Array Name, rows : Array Name }
        digests =
            Hashes.tableOf (List.reverse tables.strings) (Array.toList table)

        n : Int
        n =
            List.length erased

        knownBy : Shapes.Erased -> Array ( Shapes.Kind, Name )
        knownBy by =
            Array.foldl
                (\row acc -> Array.push (Shapes.knownWith by { textAt = Hashes.digestIn digests.strings, raw = Hashes.digestIn digests.rows } (knownIn acc) (Array.length acc) row) acc)
                Array.empty
                table

        knownIn : Array ( Shapes.Kind, Name ) -> Int -> ( Shapes.Kind, Name )
        knownIn known i =
            Maybe.withDefault ( Shapes.Unsure, ( 0, 0 ) ) (Array.get i known)

        leftOf : Int -> Maybe Name
        leftOf row =
            case knownIn (knownBy Dict.empty) row of
                ( Shapes.Plain, left ) ->
                    Just left

                _ ->
                    Nothing

        known_ : Array ( Shapes.Kind, Name )
        known_ =
            knownBy (Dict.fromList (List.map2 (\from to -> ( Hashes.digestIn digests.rows from, leftOf to )) (List.take n rows) (List.take n (List.drop n rows))))
    in
    List.drop (2 * n) rows
        |> List.map (Shapes.shapeWith (\i -> Array.get i table) (knownIn known_) >> Shapes.keyOf held)



-- ====== TYPES ======


takes : List Mono.MonoType -> Mono.MonoType -> Mono.MonoType
takes =
    Mono.mFunction (Mono.LSet [ 1 ])


wrap : Mono.MonoType -> Mono.MonoType
wrap inside =
    Mono.mCustom (ModuleName.Canonical ( "author", "project" ) "Main") "Wrap" [ inside ]


stages : Mono.MonoType -> Int
stages tipe =
    case tipe of
        Mono.MFunction _ _ result ->
            1 + stages (Hash.value result)

        _ ->
            0


{-| All arguments in one stage, as the keys have them.
-}
flat : Mono.MonoType -> Mono.MonoType
flat tipe =
    let
        go : List Mono.MonoType -> Mono.MonoType -> Mono.MonoType
        go before t =
            case t of
                Mono.MFunction _ args result ->
                    go (before ++ List.map Hash.value args) (Hash.value result)

                _ ->
                    takes before t
    in
    go [] tipe


function : Int -> Fuzzer Mono.MonoType
function depth =
    Fuzz.map3 (\args result set -> Mono.mFunction set args result) (Fuzz.listOfLengthBetween 1 2 (type_ depth)) (type_ depth) annotation


type_ : Int -> Fuzzer Mono.MonoType
type_ depth =
    if depth == 0 then
        Fuzz.oneOfValues [ Mono.MInt, Mono.MString, Mono.MVar TypeIds.firstMVarId Mono.CEcoValue, Mono.MVar TypeIds.firstMVarId Mono.CNumber ]

    else
        let
            part : Fuzzer Mono.MonoType
            part =
                type_ (depth - 1)
        in
        Fuzz.oneOf
            [ part
            , part
            , Fuzz.map Mono.mList part
            , Fuzz.map2 (\a b -> Mono.mTuple (Mono.T2 a b)) part part
            , Fuzz.map (\a -> Mono.mRecord (Dict.fromList [ ( "a", a ) ])) part
            , Fuzz.map wrap part
            , Fuzz.map3 (\set a b -> Mono.mFunction set [ a ] b) annotation part part
            ]


annotation : Fuzzer Mono.LambdaSetAnno
annotation =
    Fuzz.oneOfValues [ Mono.LSet [ 1 ], Mono.LSet [ 1, 2 ], Mono.LPartial [ 2 ], Mono.LTop Mono.tkWiden ]


{-| Changes what `Mono.eqLayout` does not look at.
-}
otherwise : Fuzzer (Mono.MonoType -> Mono.MonoType)
otherwise =
    let
        with : Mono.LambdaSetAnno -> Mono.MonoType -> Mono.MonoType
        with set tipe =
            let
                again : Hash.Hashed Mono.MonoType -> Mono.MonoType
                again =
                    Hash.value >> with set
            in
            case tipe of
                Mono.MVar id Mono.CEcoValue ->
                    Mono.MVar (Id.succ id) Mono.CEcoValue

                Mono.MList a ->
                    Mono.mList (again a)

                Mono.MTuple (Mono.T2 a b) ->
                    Mono.mTuple (Mono.T2 (again a) (again b))

                Mono.MRecord fields ->
                    Mono.mRecord (Dict.map (\_ -> again) fields)

                Mono.MCustom home name args ->
                    Mono.mCustom home name (List.map again args)

                Mono.MFunction _ args result ->
                    Mono.mFunction set (List.map again args) (again result)

                _ ->
                    tipe
    in
    Fuzz.map with annotation
