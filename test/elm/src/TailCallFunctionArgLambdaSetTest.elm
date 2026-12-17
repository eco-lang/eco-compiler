module TailCallFunctionArgLambdaSetTest exposing (main)

{-| A self tail call passes each argument into its parameter: a function passed there joins the
parameter's lambda set, whatever form the argument takes.

The loops below start with `identity` in a function parameter and tail-call themselves with another
function in it: an annotated `let`-bound composition, an annotated `let`-bound lambda, an annotated
`let`-bound `if` that picks one of two functions, an annotated `let`-bound call that returns a
function, the loop's other function parameter (the two are swapped), a state-monad continuation, a
loop that is itself `let`-bound, and a loop that returns the function it builds. Under lambda-set
specialization the solver engine read the parameters' types once, from the loop's demand, before
translating the body, so a function that only a tail call brings was missing from them: the
parameter kept the set `{ identity }`, every call through it was devirtualized to `identity`, and
the functions passed by the tail calls never ran. The compiler's own `Compiler.Type.Solve.solveGo`
is such a loop (its continuation `cont`), so the native compiler skipped its occurs checks
(plans/eco-0.3.0-elm-exp-issue-fixes.md F1).

-}

import Html exposing (text)


-- CHECK: compose: 6
-- CHECK: lambda: 6
-- CHECK: if: 5
-- CHECK: call: 10
-- CHECK: swap: 101
-- CHECK: state: (3,[1,1,1])
-- CHECK: local: 16
-- CHECK: returned: 6


goCompose : List Int -> (Int -> Int) -> Int -> Int
goCompose xs cont acc =
    case xs of
        [] ->
            cont acc

        x :: rest ->
            let
                newCont : Int -> Int
                newCont =
                    (\n -> n + x) >> cont
            in
            goCompose rest newCont acc


goLambda : List Int -> (Int -> Int) -> Int -> Int
goLambda xs cont acc =
    case xs of
        [] ->
            cont acc

        x :: rest ->
            let
                newCont : Int -> Int
                newCont =
                    \n -> cont (n + x)
            in
            goLambda rest newCont acc


goIf : List Int -> (Int -> Int) -> Int -> Int
goIf xs cont acc =
    case xs of
        [] ->
            cont acc

        x :: rest ->
            let
                newCont : Int -> Int
                newCont =
                    if x > 1 then
                        \n -> cont (n + x)

                    else
                        cont
            in
            goIf rest newCont acc


pick : Bool -> (Int -> Int) -> (Int -> Int)
pick b f =
    if b then
        f

    else
        \n -> n * 10


goCall : List Int -> (Int -> Int) -> Int -> Int
goCall xs cont acc =
    case xs of
        [] ->
            cont acc

        x :: rest ->
            let
                newCont : Int -> Int
                newCont =
                    pick (x > 5) cont
            in
            goCall rest newCont acc


swap : Int -> (Int -> Int) -> (Int -> Int) -> Int -> Int
swap n f g acc =
    if n <= 0 then
        f acc

    else
        swap (n - 1) g f (acc + 1)



-- A state monad continuation, as in Compiler.Type.Solve.solveGo.


type alias IO a =
    Int -> ( Int, a )


pure : a -> IO a
pure x =
    \s -> ( s, x )


andThen : (a -> IO b) -> IO a -> IO b
andThen f ma s0 =
    let
        ( s1, a ) =
            ma s0
    in
    f a s1


bump : List Int -> IO (List Int)
bump st s =
    ( s + 1, 1 :: st )


solveGo : List Int -> Int -> (IO (List Int) -> IO (List Int)) -> Int -> ( Int, List Int )
solveGo state n cont s0 =
    if n <= 0 then
        (pure state |> cont) s0

    else
        let
            newCont : IO (List Int) -> IO (List Int)
            newCont =
                andThen bump >> cont
        in
        solveGo state (n - 1) newCont s0


localLoop : Int -> Int
localLoop start =
    let
        loop : List Int -> (Int -> Int) -> Int -> Int
        loop xs cont acc =
            case xs of
                [] ->
                    cont acc

                x :: rest ->
                    let
                        newCont : Int -> Int
                        newCont =
                            \n -> cont (n + x)
                    in
                    loop rest newCont acc
    in
    loop [ 1, 2, 3 ] identity start


build : List Int -> (Int -> Int) -> (Int -> Int)
build xs f =
    case xs of
        [] ->
            f

        x :: rest ->
            let
                g : Int -> Int
                g =
                    \n -> f (n + x)
            in
            build rest g


main =
    let
        _ =
            Debug.log "compose" (goCompose [ 1, 2, 3 ] identity 0)

        _ =
            Debug.log "lambda" (goLambda [ 1, 2, 3 ] identity 0)

        _ =
            Debug.log "if" (goIf [ 1, 2, 3 ] identity 0)

        _ =
            Debug.log "call" (goCall [ 1 ] identity 1)

        _ =
            Debug.log "swap" (swap 1 identity (\n -> n + 100) 0)

        _ =
            Debug.log "state" (solveGo [] 3 identity 0)

        _ =
            Debug.log "local" (localLoop 10)

        _ =
            Debug.log "returned" (build [ 1, 2, 3 ] identity 0)
    in
    text "done"
