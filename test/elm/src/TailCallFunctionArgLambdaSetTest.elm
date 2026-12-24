module TailCallFunctionArgLambdaSetTest exposing (main)

{-| A self tail call passes each argument into its parameter, so a function passed there belongs to
the parameter's lambda set (the functions the parameter can be), whatever form the argument takes.

If the set held only what the loop is entered with, here `identity`, each call through the parameter
would be turned into a direct call of `identity`, and the functions that the tail calls pass would
never run. The program would print wrong results without any error. The solver engine of the
monomorphizer is open to this because it reads the parameter types once, before it translates the
body where the tail calls are.

Each loop starts with `identity` in a function parameter and tail-calls itself with another function
there: an annotated `let`-bound composition, lambda, `if` that picks one of two functions, or call
that returns a function; the loop's other function parameter (the two are swapped); or a state-monad
continuation. Two more pass a `let`-bound lambda, one in a loop that is itself `let`-bound and one
in a loop that returns the function it builds. The logged results differ from those `identity` would
give.

The compiler has such a loop itself: `Compiler.Type.Solve.solveGo` carries its checks for infinite
types in its continuation `cont`, so a native compiler with this fault would skip them.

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


{-| Passes a composition, annotated and `let`-bound. The result is `acc` plus the sum of `xs` when
`cont` is `identity`.
-}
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


{-| Does what `goCompose` does with a lambda instead of a composition.
-}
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


{-| Passes an `if` that picks a new lambda for an element above 1 and `cont` itself otherwise, so
that only the elements above 1 are added.
-}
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


{-| Returns `f` when `b` holds, and otherwise a function that multiplies by 10.
-}
pick : Bool -> (Int -> Int) -> (Int -> Int)
pick b f =
    if b then
        f

    else
        \n -> n * 10


{-| Passes the result of a call of `pick`. An element of 5 or less replaces `cont` by the
multiplication by 10.
-}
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


{-| Exchanges its two function parameters `n` times, adding 1 to `acc` each time, then applies the
one that is first.
-}
swap : Int -> (Int -> Int) -> (Int -> Int) -> Int -> Int
swap n f g acc =
    if n <= 0 then
        f acc

    else
        swap (n - 1) g f (acc + 1)



-- A state monad continuation, as in Compiler.Type.Solve.solveGo.


{-| A state monad over an `Int` state. It is a function type, so a continuation over it is a
function that takes a function.
-}
type alias IO a =
    Int -> ( Int, a )


{-| Returns an action that gives `x` and leaves the state alone.
-}
pure : a -> IO a
pure x =
    \s -> ( s, x )


{-| Runs `ma`, then the action `f` makes from its result, passing the state on.
-}
andThen : (a -> IO b) -> IO a -> IO b
andThen f ma s0 =
    let
        ( s1, a ) =
            ma s0
    in
    f a s1


{-| Adds 1 to the state and puts a 1 in front of `st`.
-}
bump : List Int -> IO (List Int)
bump st s =
    ( s + 1, 1 :: st )


{-| Passes `cont` with one more `bump` before it, `n` times, then runs the continuation on `state`.
With `cont` as `identity`, both the state and the list grow by `n`.
-}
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


{-| Runs the loop of `goLambda` as a `let`-bound function, on fixed elements that sum to 6.
-}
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


{-| Returns the function built up over `xs`, which adds their sum before it calls the first `f`.
-}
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
