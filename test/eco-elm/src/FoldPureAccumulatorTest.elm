module FoldPureAccumulatorTest exposing (main)

{-| A left fold over a state monad, starting from `pure ()`, runs every step
in order.

`imapM_ action xs` folds the indexed list with `List.foldl`, chaining each
`action i x` after the accumulator with `andThen` and discarding its result
with `map`; the first accumulator is `pure ()`. `count` adds `i` and the
string's length to `n`, so `[ "a", "bb", "ccc" ]` gives 0+1 + 1+2 + 2+3 = 9;
`record` conses `String.fromInt i ++ x` onto `log`, so `[ "x", "y" ]` gives
`[ "1y", "0x" ]`.

## eco

Guards the lambda set of the fold's accumulator, which is the monomorphizer's record of the
functions the accumulator can be. It must hold the function `pure ()` returns as well as the one
each step returns. If the step lambda were translated before its sibling argument `pure ()`, with
the set read as complete, the call `ma s` in `andThen` could become a direct call to a step's
function, and the first iteration would run that code on the closure of `pure ()`, which crashes
natively. `traverseByTier` in `Compiler.Monomorphize.Solver.Translate` gives the order of
translation. compiler/tests/Compiler/Monomorphize/Solver/LambdaArgOrderTest.elm tests the same rule
on the monomorphized program.

-}

-- CHECK: state: (9,["1y","0x"])

import Html exposing (text)


{-| The state the actions change: a running total and a list of entries, newest first.
-}
type alias State =
    { n : Int, log : List String }


{-| An action that takes a state and returns the new state with a result.
-}
type alias IO a =
    State -> ( State, a )


{-| Returns the action that leaves the state alone and gives `a`.
-}
pure : a -> IO a
pure a =
    \s -> ( s, a )


{-| Runs `ma`, then the action `f` returns for its result.
-}
andThen : (a -> IO b) -> IO a -> IO b
andThen f ma =
    \s ->
        let
            ( s1, a ) =
                ma s
        in
        f a s1


{-| Runs `ma` and applies `f` to its result.
-}
map : (a -> b) -> IO a -> IO b
map f ma =
    \s ->
        let
            ( s1, a ) =
                ma s
        in
        ( s1, f a )


{-| Runs `action` on each element and its index, first to last, and discards the results.
-}
imapM_ : (Int -> String -> IO b) -> List String -> IO ()
imapM_ action xs =
    List.foldl
        (\( i, x ) ioAcc ->
            ioAcc
                |> andThen (\_ -> action i x)
                |> map (\_ -> ())
        )
        (pure ())
        (List.indexedMap Tuple.pair xs)


{-| Adds `i` and the length of `x` to `n`, and gives `i`.
-}
count : Int -> String -> IO Int
count i x =
    \s -> ( { s | n = s.n + i + String.length x }, i )


{-| Puts `i` followed by `x` at the front of `log`.
-}
record : Int -> String -> IO ()
record i x =
    \s -> ( { s | log = (String.fromInt i ++ x) :: s.log }, () )


main =
    let
        ( s1, _ ) =
            imapM_ count [ "a", "bb", "ccc" ] { n = 0, log = [] }

        ( s2, _ ) =
            imapM_ record [ "x", "y" ] s1

        _ =
            Debug.log "state" ( s2.n, s2.log )
    in
    text "done"
