module TopLevelFloatComputedOnceTest exposing (main)

{-| A top-level `Float` computed by a call is evaluated once, however often it is used. Evaluating
it again at each use would give the same results, so only the time taken, or a log line, would show
it.

`ratio` calls `scale`, which logs, so it is neither a literal nor a constant that the compiler folds
into its uses. Each use depends on the one before, so the uses log in order on every backend, and
the first one forces `ratio`. The check lines follow each other directly: a second "computing ratio"
line between two uses means that the value was computed again. The expected output is meant to be
that of the program built with `elm make` and run in node.

-}

-- CHECK: computing ratio: 2.5
-- CHECK-NEXT: use1: 3.75
-- CHECK-NEXT: use2: 4.75
-- CHECK-NEXT: use3: 7.5

import Html exposing (text)


{-| Logs `k` and returns one and a half times it.
-}
scale : Float -> Float
scale k =
    let
        _ =
            Debug.log "computing ratio" k
    in
    k * 1.5


{-| The value under test, 3.75.
-}
ratio : Float
ratio =
    scale 2.5


main =
    let
        a =
            Debug.log "use1" ratio

        b =
            Debug.log "use2" (a + ratio - 2.75)

        c =
            Debug.log "use3" (b + ratio - 1)
    in
    text (String.fromFloat c)
