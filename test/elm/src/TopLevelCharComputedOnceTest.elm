module TopLevelCharComputedOnceTest exposing (main)

{-| A top-level `Char` computed by a call is evaluated once, however often it
is used (CGEN_068 scalar CAFs, plans/eco-0.3.0-elm-exp-issue-fixes.md F6).
`letter` calls `pick`, which logs, so it is neither a literal nor a constant that
CGEN_082 folds. Each use depends on the one before, so the uses log in order on
every backend, and the first one forces `letter`. A second "computing letter"
line means the thunk ran again. Expected output from elm make + node.

-}

-- CHECK: computing letter: 2
-- CHECK-NEXT: use1: 'C'
-- CHECK-NEXT: use2: "CC"
-- CHECK-NEXT: use3: 67

import Html exposing (text)


pick : Int -> Char
pick n =
    let
        _ =
            Debug.log "computing letter" n
    in
    Char.fromCode (65 + n)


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
