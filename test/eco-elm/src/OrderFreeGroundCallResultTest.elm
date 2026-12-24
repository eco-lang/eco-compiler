module OrderFreeGroundCallResultTest exposing (main)

{-| A call whose argument and result types have no type variable is translated once
and its callee's type is kept for the other callers (`translateGlobalCallGroundMemo`).
When the result type has an arrow, the kept type was read from the first caller's own
store, so it held the functions the first caller's other branches return, and the
second caller got them: which specs exist depended on which caller came first
(MONO\_039; found by `test.loopCheck`, which translates each spec alone). Now the
arrow is unknown in the type that is kept. The order-shuffle gate compiles this
program under every seed.

`die` is called at `Step`, an alias of a function type, in `up` and in `down`,
whose other branches return different functions.

-}

-- CHECK: up: (9,"(1+2+3)")
-- CHECK: down: (-1,"down")

import Html exposing (text)


type alias Step a =
    Int -> ( Int, a )


type Shape
    = Leaf Int
    | Pair Shape Shape
    | Wrap Shape
    | Bad


die : String -> a
die message =
    Debug.todo message


pure : a -> Step a
pure a n =
    ( n, a )


map : (a -> b) -> Step a -> Step b
map f step n =
    case step n of
        ( n1, a ) ->
            ( n1, f a )


apply : Step a -> Step (a -> b) -> Step b
apply stepA stepF n =
    case stepF n of
        ( n1, f ) ->
            case stepA n1 of
                ( n2, a ) ->
                    ( n2 + 1, f a )


up : Shape -> Step String
up shape =
    case shape of
        Leaf k ->
            pure (String.fromInt k)

        Pair a b ->
            pure (\x y -> x ++ "+" ++ y)
                |> apply (up a)
                |> apply (up b)

        Wrap a ->
            up a |> map (\x -> "(" ++ x ++ ")")

        Bad ->
            die "up"


down : Shape -> Step String
down shape =
    case shape of
        Leaf k ->
            \n -> ( n - k, "down" )

        Pair a b ->
            \n -> down b (Tuple.first (down a n))

        Wrap a ->
            down a

        Bad ->
            die "down"


shape0 : Shape
shape0 =
    Wrap (Pair (Leaf 1) (Pair (Leaf 2) (Leaf 3)))


main =
    let
        _ =
            Debug.log "up" (up shape0 5)

        _ =
            Debug.log "down" (down shape0 5)
    in
    text "done"
