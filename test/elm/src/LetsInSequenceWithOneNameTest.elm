module LetsInSequenceWithOneNameTest exposing (main)

{-| Checks a `let` that binds a name which a `let` inside a definition before it binds too, where nothing reads the second.

The optimizer moves the inner definitions out in front of the outer one. Then one chain of `let`s binds the name twice, and what
stands between has to read the first binding.

-}

-- CHECK: list: 25
-- CHECK: constructor: 25
-- CHECK: callback: Circle 4
-- CHECK: mutual: 3.5

import Html


type Pair
    = Pair Int Int


type Shape
    = Dot
    | Circle Int
    | Box Int Float


list : Int -> Int
list a =
    let
        r =
            let
                n =
                    a + 1

                m =
                    n * n
            in
            [ m, n ]
    in
    let
        n =
            Just a
    in
    case r of
        x :: _ ->
            x

        [] ->
            0


constructor : Int -> Int
constructor a =
    let
        r =
            let
                n =
                    a + 1

                m =
                    n * n
            in
            Pair m n
    in
    let
        n =
            String.fromInt a
    in
    case r of
        Pair x _ ->
            x


{-| The first `b` is a function that a callback calls.
-}
callback : Int -> Shape
callback c =
    case
        let
            b v0 v1 =
                1

            a =
                List.foldl (\v0 v1 -> b 9 2) 1 (List.take 5 [ c ])

            d =
                1
        in
        Circle 2
    of
        Circle b ->
            Circle 4

        Box a d ->
            Circle 8

        Dot ->
            Dot


{-| The names `a` and `c` are functions that call each other, and then fields.
-}
mutual : Int -> Float
mutual d =
    if
        case
            let
                c v0 v1 =
                    a v0 1

                a v0 v1 =
                    if v0 <= 0 then
                        1

                    else
                        c (v0 - 1) 1
            in
            let
                v0 =
                    c 2 5

                v1 v2 v3 =
                    1
            in
            Box d 6.5
        of
            Circle c ->
                True

            Box a c ->
                True

            Dot ->
                True
    then
        3.5

    else
        8.5


main : Html.Html msg
main =
    let
        _ =
            Debug.log "list" (list 4)

        _ =
            Debug.log "constructor" (constructor 4)

        _ =
            Debug.log "callback" (callback 2)

        _ =
            Debug.log "mutual" (mutual 2)
    in
    Html.text ""
