module FunctionParameterSetShapesTest exposing (main)

{-| A function that takes a function calls the right one when it is given two different ones,
however the two reach it.

The monomorphizer records the functions a parameter can be as its lambda set. If it reads that set
before the second function has been added, it can compile a direct call of the first one, and the
parameter then stands for that function in both places. Each logged value pairs one way of
delivering `inc` and `dec` with one way of writing the function that consumes them, and a wrong
delivery shows up as a wrong number. The shapes were chosen from generated combinations of delivery
and consumer that a compiler with this fault got wrong, and the expected values are those of the
stock Elm compiler.

The start of a name is the delivery and the rest is the consumer:

  - `tup` and `uset`: the parts of a tuple.
  - `rec`: the fields of a record.
  - `capt`: the parts of a tuple, with `dec` delivered from inside a local function.
  - `capu` and `capn`: `inc` as a part of a tuple, and `dec` named inside a local function.
  - `nt`: a recursion that is not a tail call and replaces `inc` with `dec` on the way.
  - `mut`: two mutually recursive local functions, one of which replaces the function it is given
    with `dec`.

-}

-- CHECK: tupapp: [11,9]
-- CHECK: tupcase: [11,9]
-- CHECK: tuprcomp: [9,11]
-- CHECK: tuprfld: [9,11]
-- CHECK: recflet: [11,9]
-- CHECK: recflip: [11,9]
-- CHECK: usethof: [32,28]
-- CHECK: usetiff: [11,9]
-- CHECK: captinner: [11,10]
-- CHECK: captjust: [11,10]
-- CHECK: nt2glob: [109,11]
-- CHECK: nt2lam: [109,11]
-- CHECK: ntrlet: [109]
-- CHECK: ntrloc: [109]
-- CHECK: ntlpap: [11,9]
-- CHECK: ntmk: [11,9]
-- CHECK: mutblocv: [12,11]
-- CHECK: mutbmku: [12,11]
-- CHECK: mutcnest: [10,11,11]
-- CHECK: mutcpap: [10,11,11]
-- CHECK: capurec: [13,12]
-- CHECK: capuret: [11,10]
-- CHECK: capntail: [12,9]
-- CHECK: capnapp: [11,10]

import Html exposing (text)


{-| A type that holds two functions and a function that takes one. No test here uses it.
-}
type W
    = W (Int -> Int) ((Int -> Int) -> Int) (Int -> Int)


{-| Returns `x + 1`.
-}
inc x =
    x + 1


{-| Returns `x - 1`.
-}
dec x =
    x - 1


{-| Returns a function that applies its argument to `n`, or to 3 when `n` is over 100.
-}
mk n =
    if n > 100 then
        \f -> f 3

    else
        \f -> f n


{-| Returns a function that applies its argument to `n`, which it captures through a `let`.
-}
mku n =
    let
        m =
            n + 0
    in
    \f -> f m


{-| Returns `f n`.
-}
app2 n f =
    f n


{-| Returns `f n`, taking the function first.
-}
apply f n =
    f n


{-| Applies `f` to 10.
-}
at10 f =
    f 10


{-| Applies `f` to 3. No test here uses it.
-}
at3 f =
    f 3


{-| Returns the function it is given.
-}
retf f =
    f


{-| Returns `f a`.
-}
flip2 a f =
    f a


{-| Returns `g h`. No test here uses it.
-}
on h g =
    g h


{-| Calls `g` with `inc` and with `dec`. No test here uses it.
-}
use2 g =
    [ g inc, g dec ]


{-| Calls `g` with `inc` and with `dec`. No test here uses it.
-}
useu g =
    [ g inc, g dec ]


{-| Calls the function in a record with `inc` and with `dec`. No test here uses it.
-}
user r =
    [ r.g inc, r.g dec ]


{-| Calls the middle part of a tuple with the first part and with the last.
-}
uset ( x, g, y ) =
    [ g x, g y ]


{-| Calls `g` below a non-tail recursion that replaces `x` with `dec`. No test here uses it.
-}
goR n g x =
    if n <= 0 then
        g x

    else
        100 + goR (n - 1) g dec


{-| Calls `g` below a mutual recursion with `odG`. No test here uses it.
-}
evG n g x =
    if n <= 0 then
        g x

    else
        100 + odG (n - 1) g dec


{-| Calls `g` below a mutual recursion with `evG`. Only `evG` uses it.
-}
odG n g x =
    if n <= 0 then
        g x

    else
        200 + evG (n - 1) g inc


{-| Delivers through a tuple to a lambda that passes its argument to `apply`.
-}
tupapp k =
    (\( x, g, y ) -> [ g x, g y ]) ( inc, \fn -> apply fn 10, dec )


{-| Delivers through a tuple to a lambda chosen by a `case`.
-}
tupcase k =
    (\( x, g, y ) -> [ g x, g y ])
        ( inc
        , case k of
            1 ->
                \fn -> fn 11

            _ ->
                \fn -> fn 10
        , dec
        )


{-| Delivers through a tuple, the last part first, to a lambda composed with `identity`.
-}
tuprcomp k =
    (\( x, g, y ) -> [ g y, g x ]) ( inc, identity >> (\fn -> fn 10), dec )


{-| Delivers through a tuple, the last part first, to a lambda read from a record field.
-}
tuprfld k =
    (\( x, g, y ) -> [ g y, g x ]) ( inc, { c = \fn -> fn 10, n = 1 }.c, dec )


{-| Delivers through a record to a lambda that gives its argument a local name.
-}
recflet k =
    (\r -> [ r.g r.a, r.g r.z ])
        { a = inc
        , g =
            \fn ->
                let
                    cg =
                        fn
                in
                cg 10
        , z = dec
        }


{-| Delivers through a record to a lambda that passes its argument to `flip2`.
-}
recflip k =
    (\r -> [ r.g r.a, r.g r.z ]) { a = inc, g = \fn -> flip2 10 fn, z = dec }


{-| Delivers through a tuple given to `uset`, to a lambda that passes its argument to `List.map`.
-}
usethof k =
    uset ( inc, \fn -> List.sum (List.map fn [ 10, 20 ]), dec )


{-| Delivers through a tuple given to `uset`, to a lambda chosen by an `if`.
-}
usetiff k =
    uset
        ( inc
        , if k > 2 then
            \fn -> fn 10

          else
            \fn -> fn 11
        , dec
        )


{-| Delivers through a tuple, `dec` from inside a local function, to a lambda whose own local
function captures its argument.
-}
captinner k =
    (\( x, g, y ) ->
        let
            h j =
                g y + j
        in
        [ g x, h 1 ]
    )
        ( inc
        , \fn ->
            let
                ch cy =
                    fn cy
            in
            ch 10
        , dec
        )


{-| Delivers through a tuple, `dec` from inside a local function, to a lambda taken from a `Just`.
-}
captjust k =
    (\( x, g, y ) ->
        let
            h j =
                g y + j
        in
        [ g x, h 1 ]
    )
        ( inc, Maybe.withDefault (\fn -> fn 11) (Just (\fn -> fn 10)), dec )


{-| Delivers through a non-tail recursion to the top-level function `at10`.
-}
nt2glob k =
    let
        go n x =
            if n <= 0 then
                at10 x

            else
                100 + go (n - 1) dec
    in
    [ go 1 inc, go 0 inc ]


{-| Delivers through a non-tail recursion to a lambda applied on the spot.
-}
nt2lam k =
    let
        go n x =
            if n <= 0 then
                (\fn -> fn 10) x

            else
                100 + go (n - 1) dec
    in
    [ go 1 inc, go 0 inc ]


{-| Delivers through a record updated by a non-tail recursion, to a lambda that captures a number.
-}
ntrlet k =
    let
        go n r =
            if n <= 0 then
                (let
                    z =
                        k + 7
                 in
                 \fn -> fn z
                )
                    r.h

            else
                100 + go (n - 1) { r | h = dec }
    in
    [ go 1 { h = inc, m = 1 } ]


{-| Delivers through a record updated by a non-tail recursion, to a local function.
-}
ntrloc k =
    let
        go n r =
            if n <= 0 then
                (let
                    q fn =
                        fn 10
                 in
                 q
                )
                    r.h

            else
                100 + go (n - 1) { r | h = dec }
    in
    [ go 1 { h = inc, m = 1 } ]


{-| Delivers through a recursion that builds a list, to a partially applied local function.
-}
ntlpap k =
    let
        go n g x =
            if n <= 0 then
                []

            else
                g x :: go (n - 1) g dec
    in
    go 2
        (let
            q cj fn =
                fn cj
         in
         q 10
        )
        inc


{-| Delivers through a recursion that builds a list, to a function returned by `mk`.
-}
ntmk k =
    let
        go n g x =
            if n <= 0 then
                []

            else
                g x :: go (n - 1) g dec
    in
    go 2 (mk 10) inc


{-| Delivers through two mutually recursive local functions to a lambda with a local name.
-}
mutblocv k =
    let
        ev n x =
            if n <= 0 then
                (let
                    q =
                        \fn -> fn 10
                 in
                 q
                )
                    x

            else
                1 + od (n - 1) x

        od n x =
            if n <= 0 then
                (let
                    q =
                        \fn -> fn 10
                 in
                 q
                )
                    x

            else
                1 + ev (n - 1) dec
    in
    [ ev 1 inc, ev 2 inc ]


{-| Delivers through two mutually recursive local functions to a function returned by `mku`.
-}
mutbmku k =
    let
        ev n x =
            if n <= 0 then
                mku 10 x

            else
                1 + od (n - 1) x

        od n x =
            if n <= 0 then
                mku 10 x

            else
                1 + ev (n - 1) dec
    in
    [ ev 1 inc, ev 2 inc ]


{-| Delivers through two mutually recursive local functions to a lambda whose inner lambda captures
its argument.
-}
mutcnest k =
    let
        ev n x =
            if n <= 0 then
                (\fn -> (\_ -> fn 10) 0) x

            else
                1 + od (n - 1) dec

        od n x =
            if n <= 0 then
                (\fn -> (\_ -> fn 10) 0) x

            else
                1 + ev (n - 1) x
    in
    [ ev 1 inc, ev 2 inc, od 0 inc ]


{-| Delivers through two mutually recursive local functions to `app2`.
-}
mutcpap k =
    let
        ev n x =
            if n <= 0 then
                app2 10 x

            else
                1 + od (n - 1) dec

        od n x =
            if n <= 0 then
                app2 10 x

            else
                1 + ev (n - 1) x
    in
    [ ev 1 inc, ev 2 inc, od 0 inc ]


{-| Delivers `dec` from inside a local function, to a lambda whose recursive local function captures
its argument.
-}
capurec k =
    (\( x, g ) ->
        let
            h j =
                g dec + j
        in
        [ g x, h 1 ]
    )
        ( inc
        , \fn ->
            let
                cgo cj =
                    if cj <= 0 then
                        fn 10

                    else
                        1 + cgo (cj - 1)
            in
            cgo 2
        )


{-| Delivers `dec` from inside a local function, to a lambda that calls what `retf` returns.
-}
capuret k =
    (\( x, g ) ->
        let
            h j =
                g dec + j
        in
        [ g x, h 1 ]
    )
        ( inc, \fn -> retf fn 10 )


{-| Delivers `dec` from two local functions deep, to a lambda whose tail-recursive local function
calls its argument twice.
-}
capntail k =
    (\( x, g ) ->
        let
            h j =
                let
                    hh i =
                        g dec + i
                in
                hh j
        in
        [ g x, h 1 ]
    )
        ( inc
        , \fn ->
            let
                cgo cj ca =
                    if cj <= 0 then
                        ca

                    else
                        cgo (cj - 1) (fn ca)
            in
            cgo 2 10
        )


{-| Delivers `dec` from two local functions deep, to a lambda that passes its argument to `apply`.
-}
capnapp k =
    (\( x, g ) ->
        let
            h j =
                let
                    hh i =
                        g dec + i
                in
                hh j
        in
        [ g x, h 1 ]
    )
        ( inc, \fn -> apply fn 10 )


main =
    let
        _ =
            Debug.log "tupapp" (tupapp 3)

        _ =
            Debug.log "tupcase" (tupcase 3)

        _ =
            Debug.log "tuprcomp" (tuprcomp 3)

        _ =
            Debug.log "tuprfld" (tuprfld 3)

        _ =
            Debug.log "recflet" (recflet 3)

        _ =
            Debug.log "recflip" (recflip 3)

        _ =
            Debug.log "usethof" (usethof 3)

        _ =
            Debug.log "usetiff" (usetiff 3)

        _ =
            Debug.log "captinner" (captinner 3)

        _ =
            Debug.log "captjust" (captjust 3)

        _ =
            Debug.log "nt2glob" (nt2glob 3)

        _ =
            Debug.log "nt2lam" (nt2lam 3)

        _ =
            Debug.log "ntrlet" (ntrlet 3)

        _ =
            Debug.log "ntrloc" (ntrloc 3)

        _ =
            Debug.log "ntlpap" (ntlpap 3)

        _ =
            Debug.log "ntmk" (ntmk 3)

        _ =
            Debug.log "mutblocv" (mutblocv 3)

        _ =
            Debug.log "mutbmku" (mutbmku 3)

        _ =
            Debug.log "mutcnest" (mutcnest 3)

        _ =
            Debug.log "mutcpap" (mutcpap 3)

        _ =
            Debug.log "capurec" (capurec 3)

        _ =
            Debug.log "capuret" (capuret 3)

        _ =
            Debug.log "capntail" (capntail 3)

        _ =
            Debug.log "capnapp" (capnapp 3)
    in
    text "done"
