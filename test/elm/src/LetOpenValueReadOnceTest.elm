module LetOpenValueReadOnceTest exposing (main)

{-| A `let` value whose type its definition leaves open is computed once when its uses fit one type.

The value holds a function `\x -> x`, a number and an empty list. Reading `r.n` says nothing about
the function or the list, and `r.f 1` nothing about the list. Seen one by one, the uses look like uses
at different types. The compiler can make a copy of the value
for each type, so it has to see that one is enough: `Debug.log` around the value must print one line.

`fromTuple` takes the value out of a tuple. `byName` reads one field in a later `let`.

The expected values are recorded from Elm on node.

-}

-- CHECK: tupleValue: ({ f = <function>, m = [], n = 1 },1)
-- CHECK-NOT: {{tupleValue(.|\n)*tupleValue}}
-- CHECK: fromTuple: (1,1,2)
-- CHECK: byNameValue: { f = <function>, m = [], n = 1 }
-- CHECK-NOT: {{byNameValue(.|\n)*byNameValue}}
-- CHECK: byName: (1,1,2)

import Html exposing (text)


fromTuple : Int -> ( Int, Int, Int )
fromTuple k =
    let
        ( r, _ ) =
            Debug.log "tupleValue" ( { f = \x -> x, n = k, m = [] }, 1 )
    in
    ( r.n, r.f 1, List.length r.m + r.f 2 )


byName : Int -> ( Int, Int, Int )
byName k =
    let
        r =
            Debug.log "byNameValue" { f = \x -> x, n = k, m = [] }

        a =
            r.n
    in
    ( a, List.length r.m + r.n, r.f 2 )


main =
    let
        _ =
            Debug.log "fromTuple" (fromTuple 1)

        _ =
            Debug.log "byName" (byName 1)
    in
    text "done"
