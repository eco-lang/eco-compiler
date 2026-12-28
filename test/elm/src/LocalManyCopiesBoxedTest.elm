module LocalManyCopiesBoxedTest exposing (main)

{-| A lambda in a local function that is used at more than eight types, where every copy captures a
value in the same place that is held in the same way but has another type.

The compiler makes a copy of a local function for each type it is used at, and the lambdas in the
first copy and in those past the eighth have one name. A call that finds the lambda by its name must
not reach the code of another copy. `texts` is given a function that the lambda does not capture, and
there are two versions of it, so that the lambda gets a function of its own for all versions. There
can be none when the copies differ, and `ECO_VALIDATE_MONO=1` stops the build if there is.

The expected values are recorded from Elm on node.

-}

-- CHECK: texts: [[2,9,9,13,13,13,23,25,21,27,29,23],[7,9,9,13,13,13,23,25,21,27,29,23]]

import Html exposing (text)


run : (Int -> Int) -> Int -> Int
run f n =
    if n <= 0 then
        0

    else
        f n + run f (n - 1)


texts : (Int -> Int) -> Int -> List Int
texts g n =
    let
        go x =
            run (\i -> i + String.length (Debug.toString x)) n
    in
    [ g 1
    , go "b"
    , go [ 1 ]
    , go [ 'a' ]
    , go [ "a" ]
    , go [ 1.5 ]
    , go (Just "abc")
    , go [ [ "a", "b" ] ]
    , go ( "a", "b" )
    , go (Just [ 1, 2, 3 ])
    , go (Just (Just 1))
    , go [ Just "x" ]
    ]


main =
    let
        _ =
            Debug.log "texts" [ texts (\x -> x + 1) 2, texts (\x -> x * 7) 2 ]
    in
    text "done"
