module EraseWrapperNullableDebugTest exposing (main)

{-| `Debug.log` and `Debug.toString` print the constructor of a wrapper that is held as its bare
field, also when that field is a `Maybe` with a representation of its own.

`W` wraps a `Maybe String`. The compiler can hold a `W` as the `Maybe` inside it, and a `Just x` as
`x` itself. A printer that is told only the erased type loses the constructor and shows
`Just Nothing` for `Just (W Nothing)`. The expected lines are what stock Elm prints.

-}

-- CHECK: ws: [Nothing,Just (W Nothing),Just (W (Just "2"))]
-- CHECK: str: ["Nothing","Just (W Nothing)","Just (W (Just \"2\"))"]
-- CHECK: w: [W Nothing,W (Just "2")]

import Html exposing (text)


{-| A wrapper whose field is itself a `Maybe`.
-}
type W
    = W (Maybe String)


{-| Returns `Nothing` for 0, `Just (W Nothing)` for 1, and `Just (W (Just s))` for any other `n`,
where `s` is its decimal form.
-}
mk : Int -> Maybe W
mk n =
    if n == 0 then
        Nothing

    else if n == 1 then
        Just (W Nothing)

    else
        Just (W (Just (String.fromInt n)))


main =
    let
        ws =
            List.map mk [ 0, 1, 2 ]

        _ =
            Debug.log "ws" ws

        _ =
            Debug.log "str" (List.map Debug.toString ws)

        _ =
            Debug.log "w" (List.map (\(W m) -> W m) (List.filterMap identity ws))
    in
    text "done"
