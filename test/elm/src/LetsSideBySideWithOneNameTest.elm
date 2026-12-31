module LetsSideBySideWithOneNameTest exposing (main)

{-| Checks definitions of one `let` that each have a `let` of their own which binds the same name, `n`.

The optimizer moves an inner `let` out in front of the definition around it when that ends in a function or a
constructor. Then there are two `n`s in one chain of `let`s, or an `n` in the chain and another inside one of its
definitions. Each definition must still read its own.

-}

-- CHECK: functions: (440,546)
-- CHECK: called under other: 606
-- CHECK: taken apart: 6400
-- CHECK: built: [Pair 9 5,Pair 20 4,Pair 1 1,Pair 9 5]
-- CHECK: in loop: [Pair 4 4,Pair 2 1,Pair 8 7,Pair 4 2]

import Html


type Pair
    = Pair Int Int


{-| The definitions are functions.
-}
functions : Int -> Int -> ( Int, Int )
functions k m =
    let
        f =
            let
                n =
                    k * 2 + m
            in
            \x -> x * n + n

        g =
            let
                n =
                    k * 3 + m
            in
            \x -> x * n - n
    in
    ( f (g m) + f k, g (f k) + g m )


{-| The function `f` is called where another `n` is in scope.
-}
calledUnderOther : Int -> Int
calledUnderOther k =
    let
        f =
            let
                n =
                    k * 2
            in
            \x -> x + n

        r =
            let
                n =
                    k * 100
            in
            f n + n
    in
    r


{-| The definitions are constructors that are taken apart at once.
-}
takenApart : Int -> Int
takenApart k =
    let
        a =
            let
                n =
                    k * 2
            in
            Pair n k

        b =
            let
                n =
                    k * 3
            in
            Pair n (n + 1)
    in
    case a of
        Pair x y ->
            case b of
                Pair z w ->
                    x * 1000 + y * 100 + z * 10 + w


{-| The definitions are constructors that are built.
-}
built : Int -> Int -> List Pair
built k m =
    let
        a =
            let
                n =
                    k + m
            in
            Pair n k

        b =
            let
                n =
                    k * m
            in
            Pair n m

        c =
            let
                n =
                    k - m
            in
            Pair n n
    in
    [ a, b, c, a ]


{-| The same in a loop, where the `let`s are compiled one step at a time.
-}
inLoop : Int -> List Pair -> List Pair
inLoop k acc =
    let
        a =
            let
                n =
                    k * 2
            in
            Pair n k

        f =
            let
                n =
                    k * 3
            in
            \x -> x + n
    in
    if k <= 0 then
        acc

    else
        inLoop (k - 1) (Pair (f k) (f 1) :: a :: acc)


main =
    let
        _ =
            Debug.log "functions" (functions 3 4)

        _ =
            Debug.log "called under other" (calledUnderOther 3)

        _ =
            Debug.log "taken apart" (takenApart 3)

        _ =
            Debug.log "built" (built 5 4)

        _ =
            Debug.log "in loop" (inLoop 2 [])
    in
    Html.text "done"
