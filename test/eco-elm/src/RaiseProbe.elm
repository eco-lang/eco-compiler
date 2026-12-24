module RaiseProbe exposing (main)

{-| A miniature state monad built from a function type alias computes the expected results.

`Step a` is an alias for `St -> ( St, a )`. `pure` and `bump` return lambdas, `andThen`
returns a lambda that threads the state, and `chain` and `tupleish` combine them with
nested `andThen` calls.

  - `result`: `chain 5` from `n = 1` bumps by 5 (giving 6), then by 6 \* 2 (giving 18), and
    returns 6 + 18, so it logs `(24,18)`.
  - `probe2`: `tupleish 5` from `n = 0` reads the counter twice (1, then 2) and returns
    5 \* 100 + 1 \* 10 + 2 = 512.

## eco

The program has the shape that arity raising is for: functions that take some arguments and return a
lambda for the rest. Arity raising merges the two stages into one function. It is meant to apply
here to `pure`, `bump` and `andThen`, whose bodies are lambdas, and to `chain`, whose body is a
call. It is off by default, so the program tests it only when compiled with `inline.arityRaise` on;
the results must be the same.

The monad is modelled on the one the compiler's type checker uses.

-}

import Html exposing (text)

-- CHECK: result: (24,18)
-- CHECK: probe2: 512


{-| The state: a counter, and a list that the program leaves empty.
-}
type alias St =
    { n : Int, hist : List Int }


{-| A computation that takes the state and gives the new state and a result.
-}
type alias Step a =
    St -> ( St, a )


{-| Gives `x` and leaves the state alone.
-}
pure : a -> Step a
pure x =
    \s -> ( s, x )


{-| Runs `ma`, then the computation `f` makes from its result, passing the state along.
-}
andThen : (a -> Step b) -> Step a -> Step b
andThen f ma =
    \s0 ->
        let
            ( s1, a ) =
                ma s0
        in
        f a s1


{-| Adds `k` to the counter and gives the new count.
-}
bump : Int -> Step Int
bump k =
    \s -> ( { s | n = s.n + k }, s.n + k )


{-| Bumps by `k`, then by twice the count that gave, and adds the two counts.
-}
chain : Int -> Step Int
chain k =
    andThen (\a -> andThen (\b -> pure (a + b)) (bump (a * 2))) (bump k)


{-| Runs a computation from a given state.
-}
run : Step a -> St -> ( St, a )
run m s =
    m s


main =
    let
        ( s1, v ) =
            run (chain 5) { n = 1, hist = [] }

        _ =
            Debug.log "result" ( v, s1.n )

        _ =
            Debug.log "probe2" probe2
    in
    text "done"


{-| Adds 1 to the counter and gives the new count. It takes the state as a parameter of its own,
where `bump` returns a lambda.
-}
mkVar : Step Int
mkVar s =
    ( { s | n = s.n + 1 }, s.n + 1 )


{-| Runs `mkVar` twice and puts `a` and the two counts together as decimal digits.
-}
tupleish : Int -> Step Int
tupleish a =
    andThen (\v1 -> andThen (\v2 -> pure (a * 100 + v1 * 10 + v2)) mkVar) mkVar


{-| The result of `tupleish 5` from a counter of 0.
-}
probe2 : Int
probe2 =
    let
        ( _, v ) =
            run (tupleish 5) { n = 0, hist = [] }
    in
    v
