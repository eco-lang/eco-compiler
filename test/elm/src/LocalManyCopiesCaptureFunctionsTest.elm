module LocalManyCopiesCaptureFunctionsTest exposing (main)

{-| A lambda in a local function that is used at many types captures a function in some copies and
plain data in others.

The compiler makes a copy of a local function for each type it is used at, and names the lambdas in the
first copy and in those past the eighth alike. Which of the captured values are functions differs
between these copies. If the name does not say which one a function is known for, the names of two
lambdas are equal and the build stops, or a call reaches the code of another copy.

`calls` uses the local function `go` at eleven types, in two versions of `calls` that differ in the
functions they are given. `pairs` does the same with a function that a pattern takes out of a tuple,
and `group` with two functions that call each other.

The expected values are recorded from Elm on node.

-}

-- CHECK: calls: [[21,15,6,6,6,6,6,6,6,6,6,6,8],[15,15,6,6,6,6,6,6,6,6,6,6,6]]
-- CHECK: pairs: [[9,9,9,9,9,9,9,9,9,9,9,9,9,9],[3,3,3,3,3,3,3,3,3,3,3,9,9,9]]
-- CHECK: group: [[21,21,9,21,9,21,9,21,9,21,9],[15,15,9,15,9,15,9,15,9,15,9]]

import Html exposing (text)


run : (Int -> Int) -> Int -> Int
run f n =
    if n <= 0 then
        0

    else
        f n + run f (n - 1)


inc : Int -> Int
inc x =
    x + 1


dec : Int -> Int
dec x =
    x - 1


use : (Int -> Int) -> List a -> Int
use f _ =
    f 7


calls : (Int -> Int) -> (Int -> Int) -> Int -> List Int
calls g h n =
    let
        go x y =
            run (\i -> i + List.length [ ( x, y ) ] - 1) n

        both f y =
            run (\i -> f i + List.length [ y ] + 3) n
    in
    [ both g 1
    , both h 1
    , go g 1
    , go 1 'a'
    , go 1 "b"
    , go 1 1.5
    , go 1 ()
    , go 1 [ 1 ]
    , go 1 [ 'a' ]
    , go 1 [ "a" ]
    , go 1 g
    , go g h
    , use g [ go 1 [ () ], go g 'a' ]
    ]


pairs : (Int -> Int) -> Int -> List Int
pairs g n =
    let
        ( first, second ) =
            ( \x -> run (\i -> i * List.length [ x ] + g 0) n, \y -> run (\i -> i + List.length [ y ]) n )
    in
    [ first g
    , first 1
    , first 'a'
    , first "b"
    , first 1.5
    , first ()
    , first [ 1 ]
    , first [ 'a' ]
    , first [ "a" ]
    , first [ g ]
    , first ( g, 1 )
    , second g
    , second 1
    , second [ g ]
    ]


group : (Int -> Int) -> Int -> List Int
group g n =
    let
        even : a -> Int -> Int
        even x k =
            if k <= 0 then
                run (\i -> i + List.length [ x ]) n

            else
                odd x (k - 1)

        odd : b -> Int -> Int
        odd y k =
            if k <= 0 then
                run (\i -> i * 2 + List.length [ y ] + g 1) n

            else
                even y (k - 1)
    in
    [ even g 3
    , even 1 3
    , even 'a' 2
    , even "b" 3
    , even 1.5 2
    , even () 3
    , even [ 1 ] 2
    , even [ 'a' ] 3
    , even [ "a" ] 2
    , even [ g ] 3
    , odd ( g, 1 ) 3
    ]


main =
    let
        _ =
            Debug.log "calls" [ calls inc dec 3, calls dec dec 3 ]

        _ =
            Debug.log "pairs" [ pairs inc 3, pairs dec 3 ]

        _ =
            Debug.log "group" [ group inc 3, group dec 3 ]
    in
    text "done"
