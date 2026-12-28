module E2 exposing (main)
import Dict
import Platform

f : List ( Int, { a | payload : Int } ) -> List Int
f cands =
    let
        att live n =
            let
                m = Dict.fromList live
                go t = case Dict.get t m of
                         Just c -> t :: go c.payload
                         Nothing -> [ t ]
            in if n > 0 then go 1 else att live (n + 1)
    in att cands 0

main : Program () () ()
main =
    let
        _ = Debug.log "r" (f [ ( 1, { payload = 2, isMaybe = True, nullIndex = 7 } ) ])
    in
    Platform.worker { init = \_ -> ( (), Cmd.none ), update = \_ x -> ( x, Cmd.none ), subscriptions = \_ -> Sub.none }
