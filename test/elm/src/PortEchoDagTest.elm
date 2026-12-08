port module PortEchoDagTest exposing (main)

{-| A payload in which one value is shared many times (a DAG) comes back equal.

The list holds the same record 1000 times, and the record's list of tags is
shared by two fields. Natively the value is copied with its sharing kept
(plans/native-port-values.md: a retain copies each object once), so the echo
costs one copy of each distinct object; the JS backend copies through JSON. The
harness echo feeds every `echoOut` payload back into `echoIn`.

-}

-- CHECK: PortEchoDagTest got: 1000 rows, 3 tags, same: True

import Platform


type alias Row =
    { name : String, tags : List String, alsoTags : List String }


port echoOut : List Row -> Cmd msg


port echoIn : (List Row -> msg) -> Sub msg


tags : List String
tags =
    [ "a", "b", "c" ]


row : Row
row =
    { name = "shared", tags = tags, alsoTags = tags }


rows : List Row
rows =
    List.repeat 1000 row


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
