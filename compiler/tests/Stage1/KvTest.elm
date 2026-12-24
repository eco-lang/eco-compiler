module Stage1.KvTest exposing (suite)

{-| Checks eco/system's `Kv` in a JavaScript program built by stock Elm, with
eco's JavaScript kernels linked in, as this test bundle is. Its keys are hashed
there by the JavaScript FNV kernel, which gives other numbers than the native
one, so tests of the native backend would not notice a fault with these hashes.

  - The first test applies 2,000 pseudo-random inserts, updates and removes to a
    `Kv` and to a `Dict`, and compares entries and size at the end.
  - The second uses Float keys. The JavaScript hash counts only the integer part,
    so 1.25, 1.5 and 1.75 collide in full. Replacing one of them and removing the
    other two must not disturb each other, and the size counts the removals.

`test/eco-system/src/KvRandomizedTest.elm` and `KvCollisionTest.elm` make checks
of the same kind, with more kinds of key, as end-to-end tests.

-}

import Dict exposing (Dict)
import Expect
import Kv exposing (Kv)
import Test exposing (Test)


{-| The model run and the collision test.
-}
suite : Test
suite =
    Test.describe "Kv on the JavaScript backend"
        [ Test.test "2,000 pseudo-random inserts, updates and removes agree with a Dict" <|
            \_ ->
                let
                    ( kv, model ) =
                        List.foldl step ( Kv.empty, Dict.empty ) (List.range 1 2000)
                in
                Expect.equal
                    ( Dict.toList model, Dict.size model )
                    ( List.sort (Kv.foldUnordered (\k v acc -> ( k, v ) :: acc) [] kv), Kv.size kv )
        , Test.test "Float keys whose hashes collide are kept apart, replaced and removed" <|
            \_ ->
                let
                    keys =
                        [ 1.25, 1.5, 1.75 ] ++ List.map toFloat (List.range 2 500)

                    kv =
                        Kv.fromList (List.indexedMap (\i k -> ( k, i )) keys)

                    replaced =
                        Kv.insert 1.5 -1 kv

                    removed =
                        Kv.remove 1.25 (Kv.remove 1.75 replaced)
                in
                Expect.equal
                    [ Kv.get 1.25 kv, Kv.get 1.5 replaced, Kv.get 1.5 removed, Kv.get 1.75 removed, Just (Kv.size removed) ]
                    [ Just 0, Just -1, Just -1, Nothing, Just (List.length keys - 2) ]
        ]


{-| Applies the insert, remove or update that the number `i` selects to both the
`Kv` and its model. The key is one of at most 257, so operations often meet a
key that is present.
-}
step : Int -> ( Kv String Int, Dict String Int ) -> ( Kv String Int, Dict String Int )
step i ( kv, model ) =
    let
        r =
            modBy 2147483647 (i * 48271 * 7919)

        key =
            "k" ++ String.fromInt (modBy 257 r)
    in
    case modBy 3 (r // 257) of
        0 ->
            ( Kv.insert key i kv, Dict.insert key i model )

        1 ->
            ( Kv.remove key kv, Dict.remove key model )

        _ ->
            ( Kv.update key (Maybe.map ((+) 1)) kv, Dict.update key (Maybe.map ((+) 1)) model )
