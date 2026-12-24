module TopLevelCharComputedOnceTest exposing (main)

{-| A top-level `Char` computed by a call is evaluated once, however often it is used. Evaluating it
again at each use would give the same results, so only the time taken, or a log line, would show it.

`letter` calls `pick`, which logs, so it is neither a literal nor a constant that the compiler folds
into its uses. Each use depends on the one before, so the uses log in order on every backend, and
the first one forces `letter`. The check lines follow each other directly: a second "computing
letter" line between two uses means that the value was computed again. The expected output is meant
to be that of the program built with `elm make` and run in node.

-}

-- CHECK: computing letter: 2
-- CHECK-NEXT: use1: 'C'
-- CHECK-NEXT: use2: "CC"
-- CHECK-NEXT: use3: 67

import Html exposing (text)


{-| Logs `n` and returns the letter `n` places after `'A'`.
-}
pick : Int -> Char
pick n =
    let
        _ =
            Debug.log "computing letter" n
    in
    Char.fromCode (65 + n)


{-| The value under test, `'C'`.
-}
letter : Char
letter =
    pick 2


main =
    let
        a =
            Debug.log "use1" letter

        b =
            Debug.log "use2" (String.fromList [ a, letter ])

        c =
            Debug.log "use3" (Char.toCode letter + String.length b - 2)
    in
    text (String.fromInt c)
