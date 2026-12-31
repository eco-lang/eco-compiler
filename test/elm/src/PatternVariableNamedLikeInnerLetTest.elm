module PatternVariableNamedLikeInnerLetTest exposing (main)

{-| Checks a `case` on a `let` expression whose pattern binds a name that the `let` binds too.

The optimizer knows the constructor, so it turns the branch into a chain of `let`s that binds the name twice, with other
definitions between the two. Those have to read the first binding, also when nothing reads the second.

-}

-- CHECK: value: 12
-- CHECK: function: 15
-- CHECK: loop: 375
-- CHECK: group: 16
-- CHECK: three: 8414

import Html


type Pair
    = Pair Int Int
    | None


{-| The pattern's `n` is not read.
-}
value : Int -> Int
value a =
    case
        let
            n =
                a + 1

            v =
                n * n
        in
        Just n
    of
        Just n ->
            a * 3

        Nothing ->
            0


{-| A function between the two reads the first `n`.
-}
function : Int -> Int
function a =
    case
        let
            n =
                a + 1

            f =
                \x -> x * n

            m =
                f 3
        in
        Pair n m
    of
        Pair n k ->
            k

        None ->
            0


{-| A function that calls itself reads the first `n`.
-}
loop : Int -> Int
loop a =
    case
        let
            n =
                a + 1

            f x =
                if x > 100 then
                    x

                else
                    f (x * n)

            m =
                f 3
        in
        Pair m n
    of
        Pair k n ->
            k

        None ->
            0


{-| Two functions that call each other, of which one has the name of the pattern's variable.
-}
group : Int -> Int
group a =
    case
        let
            up k =
                if k <= 0 then
                    a

                else
                    down (k - 1) + 1

            down k =
                if k <= 0 then
                    a * 2

                else
                    up (k - 1) + 2

            m =
                up 3
        in
        Pair m a
    of
        Pair down up ->
            a + down

        None ->
            0


{-| The name is bound three times.
-}
three : Int -> Int
three a =
    case
        case
            let
                n =
                    a + 1

                v =
                    n * n
            in
            Pair n v
        of
            Pair n w ->
                let
                    m =
                        w + a

                    k =
                        m * m
                in
                Pair m k

            None ->
                None
    of
        Pair n k ->
            k * 10 + a

        None ->
            0


main : Html.Html msg
main =
    let
        _ =
            Debug.log "value" (value 4)

        _ =
            Debug.log "function" (function 4)

        _ =
            Debug.log "loop" (loop 4)

        _ =
            Debug.log "group" (group 4)

        _ =
            Debug.log "three" (three 4)
    in
    Html.text ""
