module TailMaybe exposing (main)

import Platform


loop : Int -> ( a, Int ) -> Maybe a -> Maybe a
loop n p b =
    if n <= 0 then
        b

    else
        let
            c =
                case p of
                    ( x, _ ) ->
                        if n > 100 then
                            Nothing

                        else
                            Just x
        in
        loop (n - 1) p c


type alias Rec a =
    { b : Maybe a, n : Int }


upd : ( a, Int ) -> Rec a -> Rec a
upd p r =
    if r.n <= 0 then
        r

    else
        let
            c =
                case p of
                    ( x, _ ) ->
                        if r.n > 100 then
                            Nothing

                        else
                            Just x
        in
        upd p { r | b = c, n = r.n - 1 }


show : Maybe String -> String
show m =
    case m of
        Just s ->
            "J" ++ s

        Nothing ->
            "N"


main : Program () () ()
main =
    let
        r =
            List.range 0 4

        _ =
            Debug.log "loop" (List.map (\n -> show (loop n ( String.fromInt n, n ) (Just "x"))) r)

        _ =
            Debug.log "upd" (List.map (\n -> show (upd ( String.fromInt n, n ) { b = Just "x", n = n }).b) r)

        _ =
            Debug.log "both" (List.map (\n -> loop n ( String.fromInt n, n ) Nothing) r)
    in
    Platform.worker { init = \_ -> ( (), Cmd.none ), update = \_ x -> ( x, Cmd.none ), subscriptions = \_ -> Sub.none }
