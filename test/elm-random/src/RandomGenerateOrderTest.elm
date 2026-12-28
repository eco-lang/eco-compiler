module RandomGenerateOrderTest exposing (main)

{-| The order in which the messages of a batch of `Random.generate` arrive, last
first as for every effect manager of Elm 0.19.1, with `Cmd.map`, a nested
`Cmd.batch` and `Cmd.none` among them.

A mapped command must give the mapped message, also when it was mapped twice.

-}

-- CHECK: order: ["six","outer (inner 5)","four","three","tagged 2","one"]

import Platform
import Random


constant : String -> Cmd String
constant text =
    Random.generate identity (Random.constant text)


init : () -> ( List String, Cmd String )
init _ =
    ( []
    , Cmd.batch
        [ constant "one"
        , Cmd.none
        , Random.generate (\n -> "tagged " ++ String.fromInt n) (Random.constant 2)
        , Cmd.batch [ constant "three", Cmd.none, constant "four" ]
        , Random.generate identity (Random.constant 5)
            |> Cmd.map (\n -> "inner " ++ String.fromInt n)
            |> Cmd.map (\text -> "outer (" ++ text ++ ")")
        , constant "six"
        ]
    )


update : String -> List String -> ( List String, Cmd String )
update msg model =
    let
        all =
            model ++ [ msg ]

        _ =
            if List.length all == 6 then
                Debug.log "order" all

            else
                all
    in
    ( all, Cmd.none )


main : Program () (List String) String
main =
    Platform.worker { init = init, update = update, subscriptions = \_ -> Sub.none }
