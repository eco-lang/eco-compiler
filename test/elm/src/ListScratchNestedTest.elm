module ListScratchNestedTest exposing (main)

{-| The list scratch stack is pushed to inline (plans/native-perf-gaps-from-jvm-study.md P4.1): each push
re-reads the stack's arrays, so a nested accumulation that grows them (a `List.range` of up to 2,999 elements,
past the first 1,024 entries) leaves the outer loop nothing stale, and the boxed entries (Strings allocated
every iteration, across many minor collections) are kept current by the root scanner.

-}

-- CHECK: count: 60000
-- CHECK: ends: ["1:1","60000:0"]
-- CHECK: total: 566694
-- CHECK: nested: 89970000


label : Int -> String
label i =
    String.fromInt i ++ ":" ++ String.fromInt (List.length (List.range 1 (modBy 3000 i)))


build : Int -> Int -> List String -> List String
build i n acc =
    if i > n then
        List.reverse acc

    else
        build (i + 1) n (label i :: acc)


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    xs =
                        build 1 60000 []

                    _ =
                        Debug.log "count" (List.length xs)

                    _ =
                        Debug.log "ends" (List.take 1 xs ++ List.drop 59999 xs)

                    _ =
                        Debug.log "total" (List.sum (List.map String.length xs))

                    _ =
                        Debug.log "nested" (List.sum (List.map (\i -> List.length (List.range 1 (modBy 3000 i))) (List.range 1 60000)))
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
