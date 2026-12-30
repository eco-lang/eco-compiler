module Vec3Loop exposing (main)

{-| A workload for timing arithmetic on small vectors: ten million steps of `add`, `scale` and `dot`
on `Vec3` values. `Mat4Chain` beside it is the counterpart for matrices.

The steps are folded into one Float, which the program logs and shows, so the work has a result that
can be compared between compilers. The program does no timing of its own.

-}

import Html exposing (text)
import Math.Vector3 as V3 exposing (Vec3, vec3)


{-| The vector that each step of `loop` adds, and takes the dot product with.
-}
step : Vec3
step =
    vec3 0.25 -0.5 0.125


{-| Runs `n` steps from `v` and returns `acc` plus the dot products they give. A step halves the
vector, adds `step`, and takes the dot product of the new vector with `step`.

`n` must not be negative, or the loop does not end.

-}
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


{-| The sum of the dot products of the whole run.
-}
result : Float
result =
    loop 10000000 0 (vec3 1 2 3)


{-| A page that shows `result`, which is also logged.
-}
main =
    text (String.fromFloat (Debug.log "result" result))
