module Dup exposing (main)

import Platform


s : { a : Maybe String, n : Int } -> String
s r =
    Maybe.withDefault "none" r.a ++ String.fromInt r.n


i : { a : Maybe Int, n : Int } -> Int
i r =
    Maybe.withDefault 0 r.a + r.n


both : Int -> ( String, Int )
both k =
    let
        r =
            { a = Nothing, n = Debug.log "computed" k }
    in
    ( s r, i r )


main : Program () () ()
main =
    let
        _ =
            Debug.log "r" (both 3)
    in
    Platform.worker { init = \_ -> ( (), Cmd.none ), update = \_ x -> ( x, Cmd.none ), subscriptions = \_ -> Sub.none }
