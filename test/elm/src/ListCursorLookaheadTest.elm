module ListCursorLookaheadTest exposing (main)

{-| A walk that tests whether the tail is empty before it steps to it
(`[ x ] -> ...; x :: rest -> ...`) gives the right element for lists of 1 to 20 elements.

Native code walks a list with a cursor, a position in the list that is not itself a list value
(`EcoListCursor.cpp`), and the test of the tail then reads the position after the step. An error
there would end a walk early or miss the end, above all where a list is made of chunks, objects
that hold a run of elements. `lastOf` reaches the one-element case at the very end, and `pick` can
stop inside the list. `none` is the empty list.

The lists come from `List.range`, and in `reversed` from `List.reverse`, which makes chunks of a
list of four or more elements.

-}

-- CHECK: last: [1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20]
-- CHECK: pick: [1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11]
-- CHECK: none: [-1,-1]
-- CHECK: reversed: [1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1]


{-| Returns the last element, or -1 for an empty list.
-}
lastOf : List Int -> Int
lastOf xs =
    case xs of
        [ x ] ->
            x

        _ :: rest ->
            lastOf rest

        [] ->
            -1


{-| Returns the first element above `r`, or the last element if none is, or -1 for an empty list.
-}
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
