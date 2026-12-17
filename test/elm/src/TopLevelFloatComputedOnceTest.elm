module TopLevelFloatComputedOnceTest exposing (main)

{-| A top-level `Float` computed by a call is evaluated once, however often it
is used (CGEN_068 scalar CAFs, plans/eco-0.3.0-elm-exp-issue-fixes.md F6).
`ratio` calls `scale`, which logs, so it is neither a literal nor a constant that
CGEN_082 folds. Each use depends on the one before, so the uses log in order on
every backend, and the first one forces `ratio`. A second "computing ratio"
line means the thunk ran again. Expected output from elm make + node.

-}

-- CHECK: computing ratio: 2.5
-- CHECK-NEXT: use1: 3.75
-- CHECK-NEXT: use2: 4.75
-- CHECK-NEXT: use3: 7.5

import Html exposing (text)


scale : Float -> Float
scale k =
    let
        _ =
            Debug.log "computing ratio" k
    in
    k * 1.5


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
