module Min exposing (main)

import Platform


loop : Int -> Maybe String -> String
loop n m =
    if n <= 0 then
        case m of
            Just s ->
                "Just " ++ s

            Nothing ->
                "Nothing"

    else
        let
            r =
                Nothing
        in
        loop (n - 1) r


main : Program () () ()
main =
    let
        _ =
            Debug.log "loop" (loop 2 (Just "a"))
    in
    Platform.worker { init = \_ -> ( (), Cmd.none ), update = \_ x -> ( x, Cmd.none ), subscriptions = \_ -> Sub.none }
