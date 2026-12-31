module LetNamedLikeSiblingLocalFunctionTest exposing (main)

{-| A local function, and a `let` of the same name in another part of the function, whose value has a type variable of the enclosing
function. The compiler refused these functions: it asked for the type that the name is bound at and got that of the local function, so it
did not see that the type variable is the enclosing function's.
-}

-- CHECK: t: 5
-- CHECK: t: 6
-- CHECK: u: 7
-- CHECK: w: 7

import Html


t : List a -> Int
t items =
    (let
        v x =
            x
     in
     v 1 + String.length (v "a")
    )
        + (let
            v =
                ( 1, items )
           in
           List.length (Tuple.second v) + Tuple.first v + 1
          )


u : List a -> Int
u items =
    (let
        v =
            ( \x -> x, 3 )
     in
     Tuple.first v (Tuple.second v)
    )
        + (let
            v =
                ( 2, items )
           in
           List.length (Tuple.second v) + Tuple.first v
          )


w : List a -> Int
w items =
    (let
        v n =
            if n <= 0 then
                0

            else
                v (n - 1)
     in
     v 3
    )
        + (let
            v =
                ( 5, items )
           in
           List.length (Tuple.second v) + Tuple.first v
          )


main : Html.Html msg
main =
    let
        _ =
            Debug.log "t" (t [ 1.5 ])

        _ =
            Debug.log "t" (t [ "a", "b" ])

        _ =
            Debug.log "u" (u [ 1.5, 2.5 ])

        _ =
            Debug.log "w" (w [ 1.5, 2.5 ])
    in
    Html.text ""
