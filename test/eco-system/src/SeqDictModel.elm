module SeqDictModel exposing (run)

{-| Checks SeqDict and SeqSet against the simplest thing that behaves the same, a plain list of
pairs, for SeqDictRandomizedTest. This is not a test itself: it has no `main`.

A pseudo-random sequence of inserts and removes, with keys of several kinds, is applied to a SeqDict
and to the list side by side. Some fixed checks of SeqDict and SeqSet follow.

-}

import Dict
import SeqDict exposing (SeqDict)
import SeqSet


{-| A key of one of eight kinds. Ints, Strings, tuples, records, lists, Dicts, Chars and a bare
constructor are each hashed in their own way.
-}
type Key
    = KInt Int
    | KStr String
    | KPair ( Int, String )
    | KRec { a : Int, b : Float }
    | KList (List Int)
    | KDict (Dict.Dict Int String)
    | KChar Char
    | KNothing


{-| Returns the number after `seed` in a fixed pseudo-random sequence, so that each run does the
same steps and the test needs no elm/random.
-}
next : Int -> Int
next seed =
    modBy 2147483647 (seed * 48271)


{-| Returns the key for `n`. There are few enough different keys that the sequence of steps meets
the same one many times.
-}
keyFor : Int -> Key
keyFor n =
    let
        v =
            modBy 300 n
    in
    case modBy 8 n of
        0 ->
            KInt (v - 150)

        1 ->
            -- Built by ++, so that a backend may hold some as ropes and others flat.
            KStr (String.repeat (modBy 3 v) "ab" ++ String.fromInt v)

        2 ->
            KPair ( v, String.fromInt (v * 7) )

        3 ->
            KRec { a = v, b = toFloat v / 4 }

        4 ->
            KList (List.range 0 (modBy 20 v))

        5 ->
            -- Meant to fill equal Dicts in two orders, so that their trees can differ. But `n` is
            -- odd here, so only the second branch is ever taken.
            if modBy 2 n == 0 then
                KDict (Dict.fromList (List.map (\i -> ( i, String.fromInt i )) (List.range 0 (modBy 9 v))))

            else
                KDict (Dict.fromList (List.reverse (List.map (\i -> ( i, String.fromInt i )) (List.range 0 (modBy 9 v)))))

        6 ->
            KChar (Char.fromCode (65 + modBy 50 v))

        _ ->
            KNothing


{-| The SeqDict under test and the list it must agree with.

`ref` holds the pairs in insertion order. `seed` is the last pseudo-random number. `errors` names
the steps after which the two disagreed, the latest first.

-}
type alias Model =
    { dict : SeqDict Key Int, ref : List ( Key, Int ), seed : Int, errors : List String }


{-| Does to a list of pairs what `SeqDict.insert` does to a SeqDict: replaces the value of a present
key where it stands, or adds the pair at the end.
-}
refInsert : Key -> Int -> List ( Key, Int ) -> List ( Key, Int )
refInsert k v ref =
    if List.any (\( k2, _ ) -> k2 == k) ref then
        List.map
            (\( k2, v2 ) ->
                if k2 == k then
                    ( k2, v )

                else
                    ( k2, v2 )
            )
            ref

    else
        ref ++ [ ( k, v ) ]


{-| Removes a pseudo-random key from both dictionaries, or inserts it with the value `i`, and
records an error unless the lookup of that key and the size then agree. About one step in three is a
removal.
-}
step : Int -> Model -> Model
step i model =
    let
        seed =
            next model.seed

        k =
            keyFor (seed // 7)

        m =
            if modBy 3 seed == 0 then
                { model | dict = SeqDict.remove k model.dict, ref = List.filter (\( k2, _ ) -> k2 /= k) model.ref, seed = seed }

            else
                { model | dict = SeqDict.insert k i model.dict, ref = refInsert k i model.ref, seed = seed }

        lookupOk =
            SeqDict.get k m.dict == (List.filter (\( k2, _ ) -> k2 == k) m.ref |> List.head |> Maybe.map Tuple.second)
    in
    if lookupOk && SeqDict.size m.dict == List.length m.ref then
        m

    else
        { m | errors = ("step " ++ String.fromInt i) :: m.errors }


{-| Returns the names of the checks that fail, and so an empty list when everything passes: 3,000
steps, then the order and every lookup of the final dictionary, then the fixed checks.

`contentEquality` adds the checks that `==` ignores removed entries. They need a `==` that knows
SeqDict: `seqDictEq` in elm-kernel/src/core/Utils.cpp natively, and
compiler/kernel-overrides/SeqDictEquality.js on JavaScript.

-}
run : { contentEquality : Bool } -> List String
run { contentEquality } =
    let
        final =
            List.foldl step { dict = SeqDict.empty, ref = [], seed = 12345, errors = [] } (List.range 1 3000)

        orderOk =
            SeqDict.toList final.dict == final.ref

        set =
            SeqSet.fromList [ "c", "a", "b", "a" ]

        bigDict =
            SeqDict.fromList (List.map (\i -> ( i, i * 2 )) (List.range 1 20000))

        -- Leaves a gap: SeqDict compacts its array only when fewer than half the places are live.
        withHole =
            SeqDict.fromList (List.map (\i -> ( i, String.fromInt i )) (List.range 1 10)) |> SeqDict.remove 1

        withoutHole =
            SeqDict.fromList (List.map (\i -> ( i, String.fromInt i )) (List.range 2 10))

        checks =
            [ ( "insertion order kept", orderOk )
            , ( "every key found", List.all (\( k, v ) -> SeqDict.get k final.dict == Just v) final.ref )
            , ( "SeqSet keeps order", SeqSet.toList set == [ "c", "a", "b" ] )
            , ( "big dict", SeqDict.size bigDict == 20000 && SeqDict.get 12345 bigDict == Just 24690 )
            , ( "big dict removes", SeqDict.size (List.foldl SeqDict.remove bigDict (List.range 1 19990)) == 10 )
            , ( "unorderedEquals"
              , SeqDict.unorderedEquals (SeqDict.fromList [ ( 1, "a" ), ( 2, "b" ) ]) (SeqDict.fromList [ ( 2, "b" ), ( 1, "a" ) ])
              )
            , ( "Dict keys by content"
              , SeqDict.get (Dict.fromList [ ( 1, 1 ), ( 2, 2 ), ( 3, 3 ) ])
                    (SeqDict.singleton (Dict.fromList [ ( 3, 3 ), ( 2, 2 ), ( 1, 1 ) ]) "found")
                    == Just "found"
              )
            , ( "== keeps insertion order", SeqDict.fromList [ ( 1, "a" ), ( 2, "b" ) ] /= SeqDict.fromList [ ( 2, "b" ), ( 1, "a" ) ] )
            , ( "empty string key", SeqDict.get ("a" ++ "" |> String.dropLeft 1) (SeqDict.singleton "" 1) == Just 1 )
            ]
                ++ (if contentEquality then
                        [ ( "== ignores removed entries", withHole == withoutHole )
                        , ( "== on SeqSet", SeqSet.remove 1 (SeqSet.fromList (List.range 1 10)) == SeqSet.fromList (List.range 2 10) )
                        , ( "SeqDict keys", SeqDict.get withHole (SeqDict.singleton withoutHole "found") == Just "found" )
                        ]

                    else
                        []
                   )
    in
    List.reverse final.errors
        ++ List.filterMap
            (\( name, ok ) ->
                if ok then
                    Nothing

                else
                    Just name
            )
            checks
