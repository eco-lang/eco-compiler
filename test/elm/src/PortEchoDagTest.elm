port module PortEchoDagTest exposing (main)

{-| A payload in which one value is shared many times (a DAG) comes back equal.

The list holds the same record 1000 times, and two fields of the record share one list of tags. The
test harness sends every `echoOut` payload back in on `echoIn`. The program checks the number of
rows, the number of tags of the first row, and that the list received equals the one sent.


## eco

A native host keeps the payload by a copy that holds each shared object once, so the echo does not
cost a copy per row. The JS backend copies through JSON. The test does not check whether the sharing
is kept.

-}

-- CHECK: PortEchoDagTest got: 1000 rows, 3 tags, same: True

import Platform


{-| A record in which `tags` and `alsoTags` are the same list.
-}
type alias Row =
    { name : String, tags : List String, alsoTags : List String }


{-| Sends the rows to the harness.
-}
port echoOut : List Row -> Cmd msg


{-| Receives the rows that the harness sends back.
-}
port echoIn : (List Row -> msg) -> Sub msg


{-| The list that both fields of `row` share.
-}
tags : List String
tags =
    [ "a", "b", "c" ]


{-| The one record that every element of `rows` is.
-}
row : Row
row =
    { name = "shared", tags = tags, alsoTags = tags }


{-| The payload.
-}
rows : List Row
rows =
    List.repeat 1000 row


{-| The arrival of the rows on `echoIn`.
-}
type Msg
    = Got (List Row)


main : Program () () Msg
main =
    Platform.worker
        { init = \_ -> ( (), echoOut rows )
        , update =
            \(Got got) model ->
                let
                    first =
                        List.head got |> Maybe.map .tags |> Maybe.withDefault []

                    _ =
                        Debug.log
                            ("PortEchoDagTest got: "
                                ++ String.fromInt (List.length got)
                                ++ " rows, "
                                ++ String.fromInt (List.length first)
                                ++ " tags, same"
                            )
                            (got == rows)
                in
                ( model, Cmd.none )
        , subscriptions = \_ -> echoIn Got
        }
