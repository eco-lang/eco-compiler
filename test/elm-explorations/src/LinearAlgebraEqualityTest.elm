module LinearAlgebraEqualityTest exposing (main)

{-| `==` and `/=` on elm-explorations/linear-algebra values compare them element by element, as
Elm does by walking a `Float64Array`'s indices with `===`. Comparing them by identity or by their
bits would give wrong answers for separately built vectors, NaN and -0.

Equal values built separately are equal and unequal ones are not. A vector holding NaN equals
itself when both sides are the same value (bound to one name), but not an equal copy. -0 equals 0.
Vectors are also compared inside tuples, lists and records, and matrices inside `Maybe`. The
expected output is stock Elm's.

-}

-- CHECK: vec2 equal: True
-- CHECK: vec2 unequal: False
-- CHECK: vec2 /=: True
-- CHECK: vec3 equal: True
-- CHECK: vec3 unequal: False
-- CHECK: vec4 equal: True
-- CHECK: vec4 /=: False
-- CHECK: mat4 equal: True
-- CHECK: mat4 identity itself: True
-- CHECK: mat4 unequal: False
-- CHECK: nan vector, same name: True
-- CHECK: nan vector, equal copy: False
-- CHECK: nan vector /= itself: False
-- CHECK: -0 vs 0: True
-- CHECK: -0 vs 0, Mat4: True
-- CHECK: in tuples: True
-- CHECK: in tuples, unequal: False
-- CHECK: in lists: True
-- CHECK: in lists, unequal: False
-- CHECK: in records: True
-- CHECK: in records, unequal: False
-- CHECK: in Maybe: True
-- CHECK: Nothing: True
-- CHECK: nan in a list, same name: True

import Math.Matrix4 as M4 exposing (Mat4)
import Math.Vector2 as V2 exposing (vec2)
import Math.Vector3 as V3 exposing (Vec3, vec3)
import Math.Vector4 as V4 exposing (vec4)


{-| A NaN element, which is not equal to itself.
-}
nan : Float
nan =
    0 / 0


main : Program () () ()
main =
    Platform.worker
        { init = \_ -> ( report, Cmd.none )
        , update = \_ model -> ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }


{-| Logs the result of each comparison that the expected output lists.
-}
report : ()
report =
    let
        nanV =
            vec3 1 nan 3

        _ = Debug.log "vec2 equal" (vec2 1 2 == V2.add (vec2 0.5 1) (vec2 0.5 1))
        _ = Debug.log "vec2 unequal" (vec2 1 2 == vec2 1 2.0000000001)
        _ = Debug.log "vec2 /=" (vec2 1 2 /= vec2 2 1)
        _ = Debug.log "vec3 equal" (vec3 1 2 3 == V3.fromRecord { x = 1, y = 2, z = 3 })
        _ = Debug.log "vec3 unequal" (vec3 1 2 3 == vec3 1 2 4)
        _ = Debug.log "vec4 equal" (vec4 1 2 3 4 == V4.setW 4 (vec4 1 2 3 0))
        _ = Debug.log "vec4 /=" (vec4 1 2 3 4 /= vec4 1 2 3 4)
        _ = Debug.log "mat4 equal" (M4.identity == M4.makeScale3 1 1 1)
        _ = Debug.log "mat4 identity itself" (M4.identity == M4.identity)
        _ = Debug.log "mat4 unequal" (M4.identity == M4.makeTranslate3 0 0 1)
        _ = Debug.log "nan vector, same name" (nanV == nanV)
        _ = Debug.log "nan vector, equal copy" (nanV == vec3 1 nan 3)
        _ = Debug.log "nan vector /= itself" (nanV /= nanV)
        _ = Debug.log "-0 vs 0" (vec3 -0 0 0 == vec3 0 0 0)
        _ = Debug.log "-0 vs 0, Mat4" (M4.makeTranslate3 -0 0 0 == M4.makeTranslate3 0 0 0)
        _ = Debug.log "in tuples" (( vec2 1 2, 3 ) == ( vec2 1 2, 3 ))
        _ = Debug.log "in tuples, unequal" (( vec2 1 2, vec3 0 0 0 ) == ( vec2 1 2, vec3 0 0 1 ))
        _ = Debug.log "in lists" ([ vec3 1 2 3, V3.i ] == [ vec3 1 2 3, vec3 1 0 0 ])
        _ = Debug.log "in lists, unequal" ([ vec3 1 2 3 ] == [ vec3 1 2 3, V3.i ])
        _ = Debug.log "in records" ({ pos = vec3 1 2 3, name = "a" } == { pos = vec3 1 2 3, name = "a" })
        _ = Debug.log "in records, unequal" ({ pos = vec3 1 2 3, name = "a" } == { pos = vec3 1 2 4, name = "a" })
        _ = Debug.log "in Maybe" (M4.inverse M4.identity == Just M4.identity)
        _ = Debug.log "Nothing" (M4.inverse (M4.makeScale3 0 1 1) == Nothing)
        _ = Debug.log "nan in a list, same name" ([ nanV ] == [ nanV ])
    in
    ()
