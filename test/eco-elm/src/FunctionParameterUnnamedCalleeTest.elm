module FunctionParameterUnnamedCalleeTest exposing (main)

{-| A function parameter that is called twice, first by its name and then by its name or through
another expression, gets the right function each time.

Each of the eight functions returns `pg pf * 100` plus the result of giving `pg` a lambda that
returns 8. With `pf` as `dec` and `pg` as "apply to 6" that is 508.

In `(if k > 4 then pg else pg) (\x -> 8)` the callee is not a plain name, and the signature the
monomorphizer infers for the enclosing function does not record the lambda as something `pg` is
given. What a callee passes to the functions it is given must therefore be treated as unknown at the
call. If `pg` were specialized as a function that is given `dec` alone, the lambda would never run
and the result would be 505. `a`, `b` and `f` are the shapes in which that would happen, and the
other five reach `pg` in other ways.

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


{-| Returns `x + 1`.
-}
inc x =
    x + 1


{-| Returns `x - 1`.
-}
dec x =
    x - 1


{-| Returns `f n`. Applied to 6 alone it is the `pg` of the tests.
-}
app2 n f =
    f n


{-| Calls `pg` the second time through a `let` whose body is `pg`.
-}
a k pf pg =
    pg pf * 100
        + (let
            l4 =
                k
           in
           pg
          )
            (\x5 -> 8)


{-| Calls `pg` the second time through an `if` with `pg` in both branches.
-}
b k pf pg =
    pg pf * 100
        + (if k > 4 then
            pg

           else
            pg
          )
            (\x5 -> 8)


{-| Calls `pg` by its name both times.
-}
c k pf pg =
    pg pf * 100 + pg (\x5 -> 8)


{-| Calls `pg` the second time through a local function that returns it.
-}
d k pf pg =
    pg pf * 100
        + (let
            q x =
                pg
           in
           q k (\x5 -> 8)
          )


{-| Calls `pg` the second time through a local name for it.
-}
e k pf pg =
    pg pf * 100
        + (let
            q =
                pg
           in
           q (\x5 -> 8)
          )


{-| Calls `pg` the second time through a `case` with `pg` in both branches. Its result is logged as
`f`.
-}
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


{-| Calls `pg` the second time through `Maybe.withDefault`.
-}
g k pf pg =
    pg pf * 100 + Maybe.withDefault pg (Just pg) (\x5 -> 8)


{-| Calls `pg` the second time as an element of a list, in a lambda given to `List.map`.
-}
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
