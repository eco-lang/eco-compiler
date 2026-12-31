module PatternVariableNamedLikeInnerLetInLoopTest exposing (main)

{-| Checks, in the body of a function that calls itself in tail position, a `case` on a `let` expression whose pattern binds a name that
the `let` binds too.

The loop's body then has a chain of `let`s that binds the name twice, and the definitions between have to read the first
binding.

-}

-- CHECK: local: 70
-- CHECK: top: 40
-- CHECK: group: 36

import Html


type Pair
    = Pair Int Int
    | None


local : Int -> Int
local a =
    let
        go k acc =
            if k <= 0 then
                acc

            else
                case
                    let
                        n =
                            k + a

                        m =
                            n * 2
                    in
                    Pair n m
                of
                    Pair n x ->
                        go (k - 1) (acc + x)

                    None ->
                        acc
    in
    go 5 0


top : Int -> Int -> Int
top k acc =
    if k <= 0 then
        acc

    else
        case
            let
                n =
                    k + 1

                f =
                    \x -> x * n

                m =
                    f 2
            in
            Pair n m
        of
            Pair n x ->
                top (k - 1) (acc + x)

            None ->
                acc


{-| The first `up` is one of two functions that call each other.
-}
group : Int -> Int -> Int
group k acc =
    if k <= 0 then
        acc

    else
        case
            let
                up i =
                    if i <= 0 then
                        k

                    else
                        down (i - 1) + 1

                down i =
                    if i <= 0 then
                        k * 2

                    else
                        up (i - 1) + 2

                m =
                    up 3
            in
            Pair k m
        of
            Pair up x ->
                group (k - 1) (acc + x)

            None ->
                acc


main : Html.Html msg
main =
    let
        _ =
            Debug.log "local" (local 4)

        _ =
            Debug.log "top" (top 5 0)

        _ =
            Debug.log "group" (group 4 0)
    in
    Html.text ""
