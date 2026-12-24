module LastDemandDiscardedTest exposing (main)

{-| The compiler crashed on this program ("1 specs with a node have no stable
symbol", NAME\_001) from the day a spec was translated only once a finished node
referenced it (MONO\_041).

`viaLoop` takes two translation passes, and only the first one, which is thrown
away, demands `applyInc` at one of its types. That demand is the last of the
whole program, so the spec with the highest number never got a node, and the
constant that is hoisted out of a function afterwards was numbered one higher
than its place among the nodes.

-}

-- CHECK: loop: 34
-- CHECK: tuple: 15
-- CHECK: mutual: 10

import Html exposing (text)


type Wrapped
    = Wrapped (Int -> Int) ((Int -> Int) -> Int) (Int -> Int)


inc x =
    x + 1


dec x =
    x - 1


dbl x =
    modBy 1000 (x * 2)


chosen =
    if String.length "abc" > 2 then
        \x -> modBy 1000 (x * 3)

    else
        inc


app2 n f =
    f n


applyInc g =
    g inc


applyBoth g =
    g dec + g dbl


viaLoop k pf =
    k
        + k
        + (let
            go n x =
                if n <= 0 then
                    applyInc

                else
                    go (n - 1) pf
           in
           go 2 pf
          )
            (\z -> k + 1)


viaTuple k pf pg =
    case
        Wrapped pf
            pg
            (let
                q x =
                    x
             in
             (\( a, b ) -> a) ( q pf, q chosen )
            )
    of
        Wrapped c1 c2 c3 ->
            pg pf + k - 1


viaMutual k pf pg =
    pf
        (let
            q x =
                pg
        in
        (\z -> k)
            ( q
                (let
                    ev n x =
                        if n <= 0 then
                            applyInc

                        else
                            od (n - 1) pf

                    od n x =
                        if n <= 0 then
                            applyBoth

                        else
                            ev (n - 1) x
                in
                ev 1 pf pg
                )
            , q pf
            )
        )


main =
    let
        _ =
            Debug.log "loop" (viaLoop 11 dec)

        _ =
            Debug.log "tuple" (viaTuple 11 dec (app2 6))

        _ =
            Debug.log "mutual" (viaMutual 11 dec (app2 6))
    in
    text "done"
