module IfPrimitiveJoinTest exposing (main)

{-| An `if` at Int, Float or Char whose then branch is a type-variable result,
reached through a polymorphic helper `myCrash : String -> a`
(plans/primitive-boxing-elimination.md step 2b). The `if` declares the Elm
type's primitive as its result type, as a `case` does, so the else branch,
taken every time here, is never boxed.

-}

-- BOXES: 0
-- CHECK: isum: "210"
-- CHECK: fsum: "21"
-- CHECK: chars: "xyz"

import Eco.Crash
import Html


myCrash : String -> a
myCrash msg =
    Eco.Crash.crash ("myCrash: " ++ msg)


pickI : Int -> Int
pickI n =
    if n > 1000 then
        myCrash "too big"

    else
        n


pickF : Float -> Float
pickF x =
    if x > 1000 then
        myCrash "too big"

    else
        x


pickC : Char -> Char
pickC c =
    if c == '#' then
        myCrash "hash"

    else
        c


main =
    let
        _ =
            Debug.log "isum" (String.fromInt (List.foldl (\i acc -> acc + pickI i) 0 (List.range 1 20)))

        _ =
            Debug.log "fsum" (String.fromFloat (List.foldl (\i acc -> acc + pickF (toFloat i)) 0 (List.range 1 6)))

        _ =
            Debug.log "chars" (String.fromList (List.map pickC [ 'x', 'y', 'z' ]))
    in
    Html.text "done"
