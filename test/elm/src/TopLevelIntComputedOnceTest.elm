module TopLevelIntComputedOnceTest exposing (main)

{-| A top-level `Int` computed by a call is evaluated once, however often it is used. Evaluating it
again at each use would give the same results, so only the time taken, or a log line, would show it.

`count` calls `tally`, which logs, so it is neither a literal nor a constant that the compiler folds
into its uses. Each use depends on the one before, so the uses log in order on every backend, and
the first one forces `count`. The check lines follow each other directly: a second "computing count"
line between two uses means that the value was computed again. The expected output is meant to be
that of the program built with `elm make` and run in node.

-}

-- CHECK: computing count: 7
-- CHECK-NEXT: use1: 21
-- CHECK-NEXT: use2: 22
-- CHECK-NEXT: use3: 42

import Html exposing (text)


{-| Logs `n` and returns three times it.
-}
tally : Int -> Int
tally n =
    let
        _ =
            Debug.log "computing count" n
    in
    n * 3


{-| The value under test, 21.
-}
count : Int
count =
    tally 7


main =
    let
        a =
            Debug.log "use1" count

        b =
            Debug.log "use2" (a + count - 20)

        c =
            Debug.log "use3" (b + count - 1)
    in
    text (String.fromInt c)
