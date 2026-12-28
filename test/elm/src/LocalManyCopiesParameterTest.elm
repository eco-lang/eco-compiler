module LocalManyCopiesParameterTest exposing (main)

{-| A lambda in a local function that is used at more than eight types, where only the lambda's
parameter, or only its result, has the type in question.

The compiler makes a copy of a local function for each type it is used at, and the lambdas in the
first copy and in those past the eighth have one name. A call that finds the lambda by its name must
not reach the code of another copy. In `parameter` and `result` the lambda captures nothing, so the
captured values do not tell the copies apart.

In `parameter` the lambda gets the value. In `result` it makes one, a list of `Int` in some copies and
one of `Float` in others. In `both` it captures a function that makes one. The names
that end in `With` are the same functions with an outer parameter that is a function, which the
lambda does not capture. They are used with two different functions.

The expected values are recorded from Elm on node.

-}

-- CHECK: parameter: [3,3,5,5,10,11,9,12,13,10,16,1,3,3,2]
-- CHECK: result: ["([4],4,\"b\")","([4.5],4,\"b\")","([4],4,'c')","([4.5],4,'c')","([4],4,[1])","([4.5],4,[1])","([4],4,['a'])","([4.5],4,['a'])","([4],4,(\"a\",\"b\"))","([4.5],4,(\"a\",\"b\"))","([4],4,[\"a\"])","([4.5],4,[\"a\"])"]
-- CHECK: both: [15,15,21,21,36,27,27,36,45,36,9,9,15]
-- CHECK: parameterWith: [[4,3,3,5,5,10,11,9,12,13,10,16,1,3,3,2],[21,3,3,5,5,10,11,9,12,13,10,16,1,3,3,2]]
-- CHECK: resultWith: [["4","([4],[3],\"b\")","([4.5],[3],\"b\")","([4],[3],'c')","([4.5],[3],'c')","([4],[3],[1])","([4.5],[3],[1])","([4],[3],['a'])","([4.5],[3],['a'])","([4],[3],(\"a\",\"b\"))","([4.5],[3],(\"a\",\"b\"))","([4],[3],[\"a\"])","([4.5],[3],[\"a\"])"],["21","([4],[3],\"b\")","([4.5],[3],\"b\")","([4],[3],'c')","([4.5],[3],'c')","([4],[3],[1])","([4.5],[3],[1])","([4],[3],['a'])","([4.5],[3],['a'])","([4],[3],(\"a\",\"b\"))","([4.5],[3],(\"a\",\"b\"))","([4],[3],[\"a\"])","([4.5],[3],[\"a\"])"]]
-- CHECK: bothWith: [[4,15,15,21,21,36,27,27,36,45,36,9,9,15],[21,15,15,21,21,36,27,27,36,45,36,9,9,15]]

import Html exposing (text)


apply : (a -> Int) -> a -> Int
apply f x =
    if f x > 1000 then
        apply f x

    else
        f x


run : (Int -> Int) -> Int -> Int
run f n =
    if n <= 0 then
        0

    else
        f n + run f (n - 1)


twice : (() -> a) -> ( a, a )
twice f =
    ( f (), f () )


parameter : Int -> List Int
parameter k =
    let
        go x =
            apply (\y -> String.length (Debug.toString y)) x
    in
    [ go "b", go [ 1 ], go [ 'a' ], go [ "a" ], go (Just "abc"), go [ [ "a", "b" ] ], go ( "a", "b" ), go (Just [ 1, 2, 3 ]), go (Just (Just k)), go [ Just "x" ], go { a = "abcdef" }, go 1, go 1.5, go 'c', go () ]


result : Int -> List String
result n =
    let
        literal x y =
            let
                ( first, second ) =
                    twice (\() -> [ 3 ])
            in
            Debug.toString ( List.map (\v -> v + x) first, List.length second + n, y )
    in
    [ literal 1 "b", literal 1.5 "b", literal 1 'c', literal 1.5 'c', literal 1 [ 1 ], literal 1.5 [ 1 ], literal 1 [ 'a' ], literal 1.5 [ 'a' ], literal 1 ( "a", "b" ), literal 1.5 ( "a", "b" ), literal 1 [ "a" ], literal 1.5 [ "a" ] ]


both : Int -> List Int
both n =
    let
        go wrap =
            run (\i -> String.length (Debug.toString (wrap i)) + i) n
    in
    [ go String.fromInt, go (\i -> [ i ]), go (\i -> [ 'a' ]), go (\i -> [ "a" ]), go (\i -> Just "abc"), go (\i -> [ [ "a" ] ]), go (\i -> ( "a", i )), go (\i -> Just [ i, i ]), go (\i -> Just (Just i)), go (\i -> [ Just "x" ]), go identity, go toFloat, go (\i -> 'c') ]


parameterWith : (Int -> Int) -> Int -> List Int
parameterWith g k =
    let
        go x =
            apply (\y -> String.length (Debug.toString y)) x
    in
    [ g k, go "b", go [ 1 ], go [ 'a' ], go [ "a" ], go (Just "abc"), go [ [ "a", "b" ] ], go ( "a", "b" ), go (Just [ 1, 2, 3 ]), go (Just (Just k)), go [ Just "x" ], go { a = "abcdef" }, go 1, go 1.5, go 'c', go () ]


resultWith : (Int -> Int) -> Int -> List String
resultWith g n =
    let
        literal x y =
            let
                ( first, second ) =
                    twice (\() -> [ 3 ])
            in
            Debug.toString ( List.map (\v -> v + x) first, second, y )
    in
    [ String.fromInt (g n), literal 1 "b", literal 1.5 "b", literal 1 'c', literal 1.5 'c', literal 1 [ 1 ], literal 1.5 [ 1 ], literal 1 [ 'a' ], literal 1.5 [ 'a' ], literal 1 ( "a", "b" ), literal 1.5 ( "a", "b" ), literal 1 [ "a" ], literal 1.5 [ "a" ] ]


bothWith : (Int -> Int) -> Int -> List Int
bothWith g n =
    let
        go wrap =
            run (\i -> String.length (Debug.toString (wrap i)) + i) n
    in
    [ g n, go String.fromInt, go (\i -> [ i ]), go (\i -> [ 'a' ]), go (\i -> [ "a" ]), go (\i -> Just "abc"), go (\i -> [ [ "a" ] ]), go (\i -> ( "a", i )), go (\i -> Just [ i, i ]), go (\i -> Just (Just i)), go (\i -> [ Just "x" ]), go identity, go toFloat, go (\i -> 'c') ]


main =
    let
        _ =
            Debug.log "parameter" (parameter 3)

        _ =
            Debug.log "result" (result 3)

        _ =
            Debug.log "both" (both 3)

        _ =
            Debug.log "parameterWith" [ parameterWith (\x -> x + 1) 3, parameterWith (\x -> x * 7) 3 ]

        _ =
            Debug.log "resultWith" [ resultWith (\x -> x + 1) 3, resultWith (\x -> x * 7) 3 ]

        _ =
            Debug.log "bothWith" [ bothWith (\x -> x + 1) 3, bothWith (\x -> x * 7) 3 ]
    in
    text "done"
