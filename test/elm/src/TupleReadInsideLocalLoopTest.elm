module TupleReadInsideLocalLoopTest exposing (main)

{-| Checks a tuple that is built outside a local function which calls itself, and is read only by projection inside it.

The code generator keeps such a tuple in registers. The loop is a function of its own in the output, so what it captures has to be a
heap value.

-}

-- CHECK: folded: 14
-- CHECK: withString: 14
-- CHECK: withFunction: 15
-- CHECK: triple: 29
-- CHECK: nested: 54

import Html


folded : Int -> List Int -> Int
folded c items =
    let
        pair =
            ( c + 1, c )
    in
    List.foldl (\x acc -> acc + Tuple.first pair) c items


withString : Int -> List Int -> Int
withString c items =
    let
        pair =
            ( c + 1, "s" )
    in
    List.foldl (\x acc -> acc + Tuple.first pair) c items


withFunction : Int -> Int -> Int
withFunction c n =
    let
        pair =
            ( c + 1, \x -> x + c )

        go k acc =
            if k <= 0 then
                acc

            else
                go (k - 1) (acc + Tuple.first pair)
    in
    go n 0


triple : Int -> Float -> Int -> Float
triple c f n =
    let
        t =
            ( c, f, String.fromInt c )

        go k acc =
            if k <= 0 then
                acc

            else
                case t of
                    ( a, b, s ) ->
                        go (k - 1) (acc + toFloat a + b + toFloat (String.length s))
    in
    go n 0


{-| The loop is inside another one, and both read the tuple.
-}
nested : Int -> Int -> Int
nested c n =
    let
        pair =
            ( c + 1, c * 2 )

        outer k acc =
            let
                inner j sum =
                    if j <= 0 then
                        sum

                    else
                        inner (j - 1) (sum + Tuple.first pair)
            in
            if k <= 0 then
                acc

            else
                outer (k - 1) (acc + inner k 0 + Tuple.second pair)
    in
    outer n 0


main : Html.Html msg
main =
    let
        _ =
            Debug.log "folded" (folded 4 [ 1, 2 ])

        _ =
            Debug.log "withString" (withString 4 [ 1, 2 ])

        _ =
            Debug.log "withFunction" (withFunction 4 3)

        _ =
            Debug.log "triple" (triple 12 0.5 2)

        _ =
            Debug.log "nested" (nested 4 3)
    in
    Html.text ""
