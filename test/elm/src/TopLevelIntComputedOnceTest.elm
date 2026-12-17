module TopLevelIntComputedOnceTest exposing (main)

{-| A top-level `Int` computed by a call is evaluated once, however often it
is used (CGEN_068 scalar CAFs, plans/eco-0.3.0-elm-exp-issue-fixes.md F6).
`count` calls `tally`, which logs, so it is neither a literal nor a constant that
CGEN_082 folds. Each use depends on the one before, so the uses log in order on
every backend, and the first one forces `count`. A second "computing count"
line means the thunk ran again. Expected output from elm make + node.

-}

-- CHECK: computing count: 7
-- CHECK-NEXT: use1: 21
-- CHECK-NEXT: use2: 22
-- CHECK-NEXT: use3: 42

import Html exposing (text)


tally : Int -> Int
tally n =
    let
        _ =
            Debug.log "computing count" n
    in
    n * 3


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
