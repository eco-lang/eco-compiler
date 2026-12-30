module Mat4Chain exposing (main)

{-| A workload for timing `Mat4` multiplication: a chain of a million products, each needing the one
before. `Vec3Loop` beside it is the counterpart for small vectors.

The factors alternate between a small rotation and a small translation. The finished product
transforms one point, whose coordinates are added up into one Float. The program logs and shows that
Float, so the work has a result that can be compared between compilers. It does no timing of its
own.

-}

import Html exposing (text)
import Math.Matrix4 as M4 exposing (Mat4)
import Math.Vector3 as V3 exposing (vec3)


{-| A rotation by a thousandth of a radian, about an axis that is not one of the coordinate axes.
-}
rotation : Mat4
rotation =
    M4.makeRotate 0.001 (vec3 0.3 1 0.2)


{-| A translation by at most a thousandth of a unit along each axis.
-}
translation : Mat4
translation =
    M4.makeTranslate3 0.001 -0.0005 0.0002


{-| Multiplies `m` on the left by `n` matrices, `rotation` when the count of those left is even and
`translation` when it is odd.

`n` must not be negative, or the loop does not end.

-}
loop : Int -> Mat4 -> Mat4
loop n m =
    if n == 0 then
        m

    else if modBy 2 n == 0 then
        loop (n - 1) (M4.mul rotation m)

    else
        loop (n - 1) (M4.mul translation m)


{-| The sum of the coordinates of one point after the whole chain has been applied to it.
-}
result : Float
result =
    let
        p =
            M4.transform (loop 1000000 M4.identity) (vec3 1 2 3)
    in
    V3.getX p + V3.getY p + V3.getZ p


{-| A page that shows `result`, which is also logged.
-}
main =
    text (String.fromFloat (Debug.log "result" result))
