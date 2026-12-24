module IfPrimitiveJoinTest exposing (main)

{-| An `if` at Int, Float or Char whose `then` branch calls a polymorphic crash helper,
`myCrash : String -> a`. If the `if` took a boxed result type from that branch, the `else` branch,
the one taken here, would box its value every time.

The `BOXES` line allows no boxed Int, Float or Char, and the CHECK lines give the results.

-}

-- BOXES: 0
-- CHECK: isum: "210"
-- CHECK: fsum: "21"
-- CHECK: chars: "xyz"

import Eco.Crash
import Html


{-| Ends the program through `Eco.Crash.crash`, with a prefix before `msg`.
-}
myCrash : String -> a
myCrash msg =
    Eco.Crash.crash ("myCrash: " ++ msg)


{-| Returns `n`, or crashes when it is over 1000.
-}
pickI : Int -> Int
pickI n =
    if n > 1000 then
        myCrash "too big"

    else
        n


{-| Returns `x`, or crashes when it is over 1000.
-}
pickF : Float -> Float
pickF x =
    if x > 1000 then
        myCrash "too big"

    else
        x


{-| Returns `c`, or crashes when it is `'#'`.
-}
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
