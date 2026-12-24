module FunctionParameterSetShapesTest exposing (main)

{-| Functions whose function parameter is called with two different functions.

Each value here pairs one way of delivering the two functions `inc` and `dec` to a function that
takes a function (a tuple, a record, a non-tail recursion, two mutually recursive locals, ...) with
one way of writing that function. In every one of them the native compiler once read the
parameter's lambda set before the second function had been added to it, and called the first one
in both places (LSS\_046). A name is the delivery followed by the consumer.

Picked from the 506 of 2,400 generated combinations that were wrong. The expected values are stock
Elm's. See plans/incremental-front-end-05-skip-global-phase.md, "Parameter-set fix as landed".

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


type W
    = W (Int -> Int) ((Int -> Int) -> Int) (Int -> Int)


inc x =
    x + 1


dec x =
    x - 1


mk n =
    if n > 100 then
        \f -> f 3

    else
        \f -> f n


mku n =
    let
        m =
            n + 0
    in
    \f -> f m


app2 n f =
    f n


apply f n =
    f n


at10 f =
    f 10


at3 f =
    f 3


retf f =
    f


flip2 a f =
    f a


on h g =
    g h


use2 g =
    [ g inc, g dec ]


useu g =
    [ g inc, g dec ]


user r =
    [ r.g inc, r.g dec ]


uset ( x, g, y ) =
    [ g x, g y ]


goR n g x =
    if n <= 0 then
        g x

    else
        100 + goR (n - 1) g dec


evG n g x =
    if n <= 0 then
        g x

    else
        100 + odG (n - 1) g dec


odG n g x =
    if n <= 0 then
        g x

    else
        200 + evG (n - 1) g inc


tupapp k =
    (\( x, g, y ) -> [ g x, g y ]) ( inc, \fn -> apply fn 10, dec )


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


tuprcomp k =
    (\( x, g, y ) -> [ g y, g x ]) ( inc, identity >> (\fn -> fn 10), dec )


tuprfld k =
    (\( x, g, y ) -> [ g y, g x ]) ( inc, { c = \fn -> fn 10, n = 1 }.c, dec )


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


recflip k =
    (\r -> [ r.g r.a, r.g r.z ]) { a = inc, g = \fn -> flip2 10 fn, z = dec }


usethof k =
    uset ( inc, \fn -> List.sum (List.map fn [ 10, 20 ]), dec )


usetiff k =
    uset
        ( inc
        , if k > 2 then
            \fn -> fn 10

          else
            \fn -> fn 11
        , dec
        )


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


captjust k =
    (\( x, g, y ) ->
        let
            h j =
                g y + j
        in
        [ g x, h 1 ]
    )
        ( inc, Maybe.withDefault (\fn -> fn 11) (Just (\fn -> fn 10)), dec )


nt2glob k =
    let
        go n x =
            if n <= 0 then
                at10 x

            else
                100 + go (n - 1) dec
    in
    [ go 1 inc, go 0 inc ]


nt2lam k =
    let
        go n x =
            if n <= 0 then
                (\fn -> fn 10) x

            else
                100 + go (n - 1) dec
    in
    [ go 1 inc, go 0 inc ]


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


ntmk k =
    let
        go n g x =
            if n <= 0 then
                []

            else
                g x :: go (n - 1) g dec
    in
    go 2 (mk 10) inc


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


capuret k =
    (\( x, g ) ->
        let
            h j =
                g dec + j
        in
        [ g x, h 1 ]
    )
        ( inc, \fn -> retf fn 10 )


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
