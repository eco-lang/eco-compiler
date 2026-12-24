module LetValueSpecializedAtTwoTypesTest exposing (main)

{-| A polymorphic function whose let-bound values are compared with `==` must build them at the
types of the instance being compiled, also when another instance uses the same type variable as a
number.

`check` is used twice: with a function to `String` on a dict of 2,000 entries, and with a function
to `Int` on a dict of one entry. In the `String` instance `mapped` has type `Dict Int String`, which
holds no undecided `number`. If it were treated as a value to build once per numeric type it is used
at, the comparisons would build `mapped` and `fresh` a second time with the `Int` instance's
functions, and `mapped == fresh` would be `False` for equal contents.

-}

-- CHECK: deep: [True,True,True]
-- CHECK: one: [True,True,True]

import Dict exposing (Dict)
import Html exposing (text)


{-| Returns whether `Dict.map f d` agrees with the same mapping done on the list of entries: as
lists, as dicts, and for the dict rebuilt from the list. Each should be `True`.
-}
check : (comparable -> a -> b) -> Dict comparable a -> List Bool
check f d =
    let
        mapped =
            Dict.map f d

        expected =
            List.map (\( k, v ) -> ( k, f k v )) (Dict.toList d)

        fresh =
            Dict.fromList expected
    in
    [ Dict.toList mapped == expected
    , mapped == fresh
    , Dict.toList fresh == expected
    ]


{-| The keys 0 to 1999, each with three times itself as its value.
-}
big : Dict Int Int
big =
    Dict.fromList (List.map (\k -> ( k, 3 * k )) (List.range 0 1999))


main =
    let
        _ =
            Debug.log "deep" (check (\k v -> String.fromInt (k + v)) big)

        _ =
            Debug.log "one" (check (\_ v -> v + 1) (Dict.singleton 1 1))
    in
    text "done"
