module ListCursorLookaheadTest exposing (main)

{-| A walk that tests whether the tail is empty before stepping to it (`[ x ] -> ...; x :: rest -> ...`) is
rewritten by EcoListCursor to a cursor walk (plans/native-perf-gaps-from-jvm-study.md P3.4): the tail's tag test
reads the stepped position. The lists here are built by `List.range`, so they are chunked, and their lengths run
across chunk boundaries; `pick` stops inside the list, `lastOf` reaches the one-element case at the very end.

-}

-- CHECK: last: [1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20]
-- CHECK: pick: [1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11]
-- CHECK: none: [-1,-1]
-- CHECK: reversed: [1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1]


lastOf : List Int -> Int
lastOf xs =
    case xs of
        [ x ] ->
            x

        _ :: rest ->
            lastOf rest

        [] ->
            -1


pick : Int -> List Int -> Int
pick r xs =
    case xs of
        [ x ] ->
            x

        x :: rest ->
            if x > r then
                x

            else
                pick r rest

        [] ->
            -1


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    lists =
                        List.map (\n -> List.range 1 n) (List.range 1 20)

                    _ =
                        Debug.log "last" (List.map lastOf lists)

                    _ =
                        Debug.log "pick" (List.map (\xs -> pick (List.length xs // 2) xs) lists)

                    _ =
                        Debug.log "none" [ lastOf [], pick 0 [] ]

                    _ =
                        Debug.log "reversed" (List.map (\xs -> lastOf (List.reverse xs)) lists)
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
