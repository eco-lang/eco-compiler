module ListScratchNestedTest exposing (main)

{-| A list built while another list is still being built does not disturb it.


## eco

Native code collects the elements of a list that a loop builds on a per-thread stack, the list
scratch stack, and makes the list from them at the end. The code that pushes an element is inline
and reads the addresses of the stack's arrays again at each push. Had it kept them, a nested build
that makes the arrays grow would leave the outer loop writing to freed memory.

Here `label` builds a list of up to 2,999 elements for each element of the outer list, while the
arrays start with room for 1,024. The outer elements are Strings, allocated at every step, so there
is enough allocation for many minor collections while they wait on the stack, where the root scanner
has to keep them current. The `nested` line does the inner build in the callback of a `List.map`.

The lines check the length of the list, its first and last elements, the total length of its
Strings, and the sum of the inner lengths.

-}

-- CHECK: count: 60000
-- CHECK: ends: ["1:1","60000:0"]
-- CHECK: total: 566694
-- CHECK: nested: 89970000


{-| Returns `i` and the length of a list of `modBy 3000 i` elements, which it builds, as in `"1:1"`.
-}
label : Int -> String
label i =
    String.fromInt i ++ ":" ++ String.fromInt (List.length (List.range 1 (modBy 3000 i)))


{-| Returns the labels of `i` to `n` after the reverse of `acc`, in a loop that conses each label.
-}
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
