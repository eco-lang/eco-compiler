module TopLevelFunctionValueOnceTest exposing (main)

{-| A top-level value is evaluated once, even when its type becomes a function type.

`P` only wraps a function, so the compiler erases it (`Compiler.MonoOpt.EraseWrappers`) and `parser`
is left with a function type. `Compiler.MonoOpt.GlobalOptimize` makes each top-level value of such a
type a closure. If that closure held the expression `build 3` itself, each call would evaluate it
again and log "build" before its result. The results follow each other directly in the check lines,
so a "build" line between two of them fails the test. The expected output is meant to be that of the
program built with `elm make` and run in node.

-}

-- CHECK: build: 3
-- CHECK: r1: 4
-- CHECK-NEXT: r2: 5
-- CHECK-NEXT: r3: 6

import Html exposing (text)


{-| A wrapper around a function, erased by the compiler.
-}
type P
    = P (Int -> Int)


{-| Logs `k` and returns a wrapped function that adds it.
-}
build : Int -> P
build k =
    let
        _ =
            Debug.log "build" k
    in
    P (\x -> x + k)


{-| The value under test: written without parameters, and a function once `P` is erased.
-}
parser : P
parser =
    build 3


{-| Applies the wrapped function to `x`.
-}
run : P -> Int -> Int
run (P f) x =
    f x


main =
    let
        r1 =
            Debug.log "r1" (run parser 1)

        r2 =
            Debug.log "r2" (run parser (r1 - 2))

        r3 =
            Debug.log "r3" (run parser (r2 - 2))
    in
    text (String.fromInt r3)
