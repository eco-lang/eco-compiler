module Mat4Chain exposing (main)

{-| Performance check of plans/eco-0.3.0-elm-explorations-03-linear-algebra-on-tensor.md, step 8:
10^6 `Mat4` multiplications, alternating a small rotation and a small translation, then `transform`
of a point by the product, folded into one Float. Not an E2E test; the numbers are in the plan's
Notes. The result is logged, and used once: natively a
top-level Float is not memoized, so a second use would run the loop again. The stock-Elm run uses a
copy without the `Debug.log` call.
-}

import Html exposing (text)
import Math.Matrix4 as M4 exposing (Mat4)
import Math.Vector3 as V3 exposing (vec3)


rotation : Mat4
rotation =
    M4.makeRotate 0.001 (vec3 0.3 1 0.2)


translation : Mat4
translation =
    M4.makeTranslate3 0.001 -0.0005 0.0002


loop : Int -> Mat4 -> Mat4
loop n m =
    if n == 0 then
        m

    else if modBy 2 n == 0 then
        loop (n - 1) (M4.mul rotation m)

    else
        loop (n - 1) (M4.mul translation m)


result : Float
result =
    let
        p =
            M4.transform (loop 1000000 M4.identity) (vec3 1 2 3)
    in
    V3.getX p + V3.getY p + V3.getZ p


main =
    text (String.fromFloat (Debug.log "result" result))
