module Far exposing (parse)

import Bytes exposing (Bytes)
import Bytes.Decode as D


parse : Bytes -> Int
parse bytes =
    D.decode (D.unsignedInt8 |> D.andThen pick |> D.map (score 0)) bytes
        |> Maybe.withDefault 0


pick : Int -> D.Decoder (Maybe ( Int, String ))
pick n =
    if n == 0 then
        D.succeed Nothing

    else
        D.map2 (\a s -> Just ( a, s )) D.unsignedInt8 (D.string n)


score : Int -> Maybe ( Int, String ) -> Int
score n m =
    if n > 3 then
        n

    else
        case m of
            Just ( a, s ) ->
                score (n + a) (Just ( a, s ))

            Nothing ->
                n
