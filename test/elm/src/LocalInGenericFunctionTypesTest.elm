module LocalInGenericFunctionTypesTest exposing (main)

{-| A local definition inside a generic function is made for the types that the function is used at.

Where a local function or value is used at more than one type, the compiler makes a copy of it for each.
Its type can also name a type variable of the function around it, such as the `a` of `List a`. That one
is fixed by the call of the outer function, not by the use of the local. The copies were once made
without it, so in them `a` was unknown, and a `Maybe a` or an `Int` could get another form in the copy
than outside it.

In `twoLocals` and `argumentIgnored` the local function closes over a value of type `a`. In `numbers`,
`destructured` and `nestedLet` it is a number, a part of a tuple or record, or a local of a local. In
`inLambda` the outer type belongs to a lambda. `recordOfFunctions` and `functionResult` have a recursive
local function that returns an argument of the outer one.

The expected values are recorded from Elm on node.

-}

-- CHECK: twoLocals: ((3,Just 'a'),(3,Just (1,"x")))
-- CHECK: argumentIgnored: ((2,Just 'a'),(2,Just (1,"x")))
-- CHECK: numbers: ((5,5.5),(5,5.5),(4,4.5))
-- CHECK: destructured: ((10,3),(10,3),(9,3))
-- CHECK: nestedLet: ([1,1,2,2,5,5,5,1],[1,1,2,2,5,5,5,1],[1,1,2,2,5,5,5,1])
-- CHECK: inLambda: ([6,6],[6],[6])
-- CHECK: recordOfFunctions: 12
-- CHECK: functionResult: "9x"

import Array
import Html exposing (text)


twoLocals : List a -> List a -> ( Int, Maybe a )
twoLocals a b =
    let
        arrA =
            Array.fromList a

        arrB =
            Array.fromList b

        getA =
            \x -> Array.get (x - 1) arrA

        getB =
            \y -> Array.get (y - 1) arrB

        path =
            compareBoth getA getB 1 2
    in
    pathAndFirst getA getB path


compareBoth : (Int -> Maybe a) -> (Int -> Maybe a) -> Int -> Int -> List Int
compareBoth getA getB m n =
    let
        s x y =
            if getA x == getB y then
                x

            else
                y
    in
    [ s m n, s n m ]


pathAndFirst : (Int -> Maybe a) -> (Int -> Maybe a) -> List Int -> ( Int, Maybe a )
pathAndFirst getA getB path =
    ( List.sum path, getA 1 )


argumentIgnored : List a -> ( Int, Maybe a )
argumentIgnored a =
    let
        getA x =
            List.head a

        p =
            nothingAt1 getA
    in
    ( p, List.head a )


nothingAt1 : (Int -> Maybe a) -> Int
nothingAt1 g =
    if g 1 == Nothing then
        1

    else
        2


numbers : List a -> a -> ( Int, Float )
numbers a b =
    let
        v =
            ( 1, Just { g = b, k = 2 } )

        w =
            ( 2, List.head a )
    in
    ( num v + num w, num w + num v + 0.5 )


num : ( number, Maybe x ) -> number
num ( n, m ) =
    case m of
        Nothing ->
            n

        Just _ ->
            n + 1


destructured : List a -> a -> ( Int, Int )
destructured a b =
    let
        ( get, same ) =
            ( \_ -> List.head a, \x -> x )

        { g, h } =
            { g = \n -> ( n, Just { r = b } ), h = [] }

        ( ( p, q ), _ ) =
            ( ( Just b, \y -> [ y ] ), 1 )
    in
    ( count get + same 1 + countPair g 1 + countPair g "s" + List.length h + String.length (same "abc"), filled p + List.length (q 1) + List.length (q "z") )


filled : Maybe x -> Int
filled m =
    if m == Nothing then
        0

    else
        1


countPair : (y -> ( y, Maybe x )) -> y -> Int
countPair f y =
    case f y of
        ( _, Nothing ) ->
            1

        _ ->
            2


count : (Int -> Maybe x) -> Int
count f =
    if f 1 == Nothing then
        1

    else
        2


nestedLet : List a -> a -> List Int
nestedLet a b =
    let
        ( get, x ) =
            ( \y -> [ y ], Just b )

        ( pair, z, _ ) =
            ( \y -> ( y, Just b ), Just ( b, b ), List.head a )

        k q =
            let
                ( m, n ) =
                    ( \_ -> Just q, \r -> r )
            in
            count m + n 1 + String.length (n "ab")
    in
    [ List.length (get 1), List.length (get "s"), countPair pair 1, countPair pair "z", k b, k (Just b), k "s", filled z ]


inLambda : List a -> List Int
inLambda a =
    List.map
        (\q ->
            let
                g _ =
                    Just q

                ( h, _ ) =
                    ( \_ -> [ q ], 1 )

                v =
                    ( 1, Just q )
            in
            count g + countList h + Tuple.first v + num v
        )
        (List.map (\x -> [ x ]) a)


countList : (Int -> List x) -> Int
countList f =
    case f 1 of
        [] ->
            0

        _ ->
            1


inc x =
    x + 1


at3 h =
    h 3


recordOfFunctions k pg =
    let
        r4 =
            { f0 = Maybe.withDefault (\x6 -> x6) (Just (\x7 -> k))
            , f1 =
                (let
                    go8 n9 x10 x11 =
                        if n9 <= 0 then
                            pg

                        else
                            go8 (n9 - 1) x10 5
                 in
                 go8 1 k k
                )
                    (\x12 -> 9)
            }
    in
    r4.f1 + k


add a b =
    modBy 100000 (a + b * 10)


h1 g =
    g inc


show m =
    case m of
        Just ( a, b ) ->
            String.fromInt a ++ b

        Nothing ->
            "-"


functionResult k pf pg =
    let
        r4 =
            { f0 = 1
            , f1 =
                (let
                    go8 n9 x10 x11 =
                        if n9 <= 0 then
                            pg

                        else
                            go8 (n9 - 1) x10 (add 5)
                 in
                 go8 1 h1 pf
                )
                    (\x12 -> 9)
            }
    in
    show r4.f1


main =
    let
        _ =
            Debug.log "twoLocals" ( twoLocals [ 'a', 'b' ] [ 'c' ], twoLocals [ ( 1, "x" ) ] [ ( 2, "y" ) ] )

        _ =
            Debug.log "argumentIgnored" ( argumentIgnored [ 'a', 'b' ], argumentIgnored [ ( 1, "x" ) ] )

        _ =
            Debug.log "numbers" ( numbers [ 'a', 'b' ] 'c', numbers [ ( 1, Just "x" ) ] ( 1, Nothing ), numbers [] (Just 1) )

        _ =
            Debug.log "destructured" ( destructured [ 'a', 'b' ] 'c', destructured [ ( 1, Just "x" ) ] ( 1, Nothing ), destructured [] (Just 1) )

        _ =
            Debug.log "nestedLet" ( nestedLet [ 'a', 'b' ] 'c', nestedLet [ ( 1, Just "x" ) ] ( 1, Nothing ), nestedLet [] (Just 1) )

        _ =
            Debug.log "inLambda" ( inLambda [ 'a', 'b' ], inLambda [ ( 1, Just "x" ) ], inLambda [ Just 1 ] )

        _ =
            Debug.log "recordOfFunctions" (recordOfFunctions 3 at3)

        _ =
            Debug.log "functionResult" (functionResult 3 inc (\g -> Just ( g 1, "x" )))
    in
    text "done"
