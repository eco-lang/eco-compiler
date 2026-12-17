module Vec3Loop exposing (main)

{-| Performance check of plans/eco-0.3.0-elm-explorations-03-linear-algebra-on-tensor.md, step 8:
10^7 steps of `add`, `scale` and `dot` on `Vec3` values, folded into one Float. Not an E2E test;
the numbers are in the plan's Notes. The result is logged, and used once: natively a top-level Float is
not memoized, so a second use would run the loop again. The stock-Elm run uses a copy without the
`Debug.log` call.
-}

import Html exposing (text)
import Math.Vector3 as V3 exposing (Vec3, vec3)


step : Vec3
step =
    vec3 0.25 -0.5 0.125


loop : Int -> Float -> Vec3 -> Float
loop n acc v =
    if n == 0 then
        acc

    else
        let
            next =
                V3.add (V3.scale 0.5 v) step
        in
        loop (n - 1) (acc + V3.dot next step) next


result : Float
result =
    loop 10000000 0 (vec3 1 2 3)


main =
    text (String.fromFloat (Debug.log "result" result))
