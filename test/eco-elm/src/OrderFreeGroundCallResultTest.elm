module OrderFreeGroundCallResultTest exposing (main)

{-| The compiler's solver specializes functions one work item at a time, and the code generated must
not depend on the order in which it takes them. The program guards one shape where it could. The
`CHECK` lines check only the values printed; `test/scripts/check-order-shuffle.sh` compiles the
program under several orders and requires the same MLIR from each.

The shape is a call whose argument and result types have no type variable but whose result is a
function. The compiler keeps the callee's type from the first such call for later ones
(`translateGlobalCallGroundMemo` in `Compiler.Monomorphize.Solver.Translate`). That type must not
carry which functions the first caller can return, or the second caller would be given them. Here
`die` is called at `Step String` in `up` and in `down`, whose other branches return different
functions. Neither call of `die` is reached.

-}

-- CHECK: up: (9,"(1+2+3)")
-- CHECK: down: (-1,"down")

import Html exposing (text)


{-| A computation that takes a counter and gives the new counter and a result.
-}
type alias Step a =
    Int -> ( Int, a )


{-| A tree for `up` and `down` to walk. `Bad` leads to `die` and is not in `shape0`.
-}
type Shape
    = Leaf Int
    | Pair Shape Shape
    | Wrap Shape
    | Bad


{-| Crashes with `message`, at whatever type the caller needs.
-}
die : String -> a
die message =
    Debug.todo message


{-| Gives `a` and leaves the counter alone.
-}
pure : a -> Step a
pure a n =
    ( n, a )


{-| Applies `f` to the result of `step`.
-}
map : (a -> b) -> Step a -> Step b
map f step n =
    case step n of
        ( n1, a ) ->
            ( n1, f a )


{-| Runs `stepF`, then `stepA`, applies the function to the value and adds 1 to the counter.
-}
apply : Step a -> Step (a -> b) -> Step b
apply stepA stepF n =
    case stepF n of
        ( n1, f ) ->
            case stepA n1 of
                ( n2, a ) ->
                    ( n2 + 1, f a )


{-| Writes the shape as a sum, with brackets for `Wrap`. Each `Pair` adds 2 to the counter.
-}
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


{-| Takes each leaf from the counter, left to right. The result is the string "down".
-}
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


{-| A tree of the leaves 1, 2 and 3, with two `Pair`s and one `Wrap`.
-}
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
