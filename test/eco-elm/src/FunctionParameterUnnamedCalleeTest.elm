module FunctionParameterUnnamedCalleeTest exposing (main)

{-| A parameter called both by its name and through an expression.

In `(if k > 4 then pg else pg) (\x -> 8)` the callee is not a plain name, and the signature of the
function around it did not record the argument. The caller then filed `pg` as a function that is
given `dec` only, and the lambda was never run: 505 for 508 in `a`, `b` and `f`. What a callee passes
to the functions it is given is now unknown in the type a call is filed with (LSS\_046). Found
2026-12-23; see plans/incremental-front-end-05-skip-global-phase.md, "Parameter-set fix as landed".

-}

-- CHECK: a: 508
-- CHECK: b: 508
-- CHECK: c: 508
-- CHECK: d: 508
-- CHECK: e: 508
-- CHECK: f: 508
-- CHECK: g: 508
-- CHECK: h: 508

import Html exposing (text)


inc x =
    x + 1


dec x =
    x - 1


app2 n f =
    f n


a k pf pg =
    pg pf * 100
        + (let
            l4 =
                k
           in
           pg
          )
            (\x5 -> 8)


b k pf pg =
    pg pf * 100
        + (if k > 4 then
            pg

           else
            pg
          )
            (\x5 -> 8)


c k pf pg =
    pg pf * 100 + pg (\x5 -> 8)


d k pf pg =
    pg pf * 100
        + (let
            q x =
                pg
           in
           q k (\x5 -> 8)
          )


e k pf pg =
    pg pf * 100
        + (let
            q =
                pg
           in
           q (\x5 -> 8)
          )


ff k pf pg =
    pg pf
        * 100
        + (case k of
            3 ->
                pg

            _ ->
                pg
          )
            (\x5 -> 8)


g k pf pg =
    pg pf * 100 + Maybe.withDefault pg (Just pg) (\x5 -> 8)


h k pf pg =
    pg pf * 100 + List.sum (List.map (\q -> q (\x5 -> 8)) [ pg ])


main =
    let
        _ =
            Debug.log "a" (a 11 dec (app2 6))

        _ =
            Debug.log "b" (b 11 dec (app2 6))

        _ =
            Debug.log "c" (c 11 dec (app2 6))

        _ =
            Debug.log "d" (d 11 dec (app2 6))

        _ =
            Debug.log "e" (e 11 dec (app2 6))

        _ =
            Debug.log "f" (ff 11 dec (app2 6))

        _ =
            Debug.log "g" (g 11 dec (app2 6))

        _ =
            Debug.log "h" (h 11 dec (app2 6))
    in
    text "x"
