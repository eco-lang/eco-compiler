module LinearAlgebraDebugTest exposing (main)

{-| `Debug.toString` and `Debug.log` print elm-explorations/linear-algebra values as Elm does.

In Elm these values are `Float64Array`s, printed as plain objects: `{ 0 = 1, 1 = 2, 2 = 3 }`, the
elements in storage order (column by column for a Mat4) and each number as JavaScript prints it,
with -0 as `0`. Natively eco stores them as tensors, which print another way for other types, so
the four linear-algebra types need this form of their own.

The program prints each of the four types alone, a Mat4 in a `Just`, vectors inside records, a
list, a tuple and a custom type, and elements that are NaN, infinite, -0, very large or very
small. The expected output is stock Elm's.

-}

-- CHECK: vec2: "{ 0 = 1, 1 = 2 }"
-- CHECK: vec3: "{ 0 = 1.5, 1 = -2.25, 2 = 3 }"
-- CHECK: vec4: "{ 0 = 1, 1 = 2, 2 = 3, 3 = 4 }"
-- CHECK: mat4: "{ 0 = 1, 1 = 0, 2 = 0, 3 = 0, 4 = 0, 5 = 1, 6 = 0, 7 = 0, 8 = 0, 9 = 0, 10 = 1, 11 = 0, 12 = 7, 13 = 8, 14 = 9, 15 = 1 }"
-- CHECK: Just mat4: "Just { 0 = 1, 1 = 0, 2 = 0, 3 = 0, 4 = 0, 5 = 1, 6 = 0, 7 = 0, 8 = 0, 9 = 0, 10 = 1, 11 = 0, 12 = 0, 13 = 0, 14 = 0, 15 = 1 }"
-- CHECK: Nothing: "Nothing"
-- CHECK: record: "{ mass = 2, position = { 0 = 0.1, 1 = 0.2, 2 = 0.3 } }"
-- CHECK: alias record: { mass = 5, position = { 0 = 1, 1 = 0, 2 = 0 } }
-- CHECK: list: "[{ 0 = 1, 1 = 2 },{ 0 = 3, 1 = 4 }]"
-- CHECK: empty list: []
-- CHECK: tuple: ({ 0 = 1, 1 = 2 },{ 0 = 3, 1 = 4, 2 = 5 })
-- CHECK: custom: [Point { 0 = 0, 1 = 1 },Segment { 0 = 1, 1 = 2 } { 0 = 3, 1 = 4 }]
-- CHECK: special elements: { 0 = NaN, 1 = Infinity, 2 = -Infinity }
-- CHECK: negative zero: { 0 = 0, 1 = 0 }
-- CHECK: large and small: { 0 = 1e+21, 1 = 1e-7, 2 = 123456789.125 }

import Math.Matrix4 as M4
import Math.Vector2 as V2 exposing (Vec2, vec2)
import Math.Vector3 as V3 exposing (Vec3, vec3)
import Math.Vector4 as V4 exposing (vec4)


{-| A record with a vector field, built through its alias constructor.
-}
type alias Body =
    { position : Vec3, mass : Float }


{-| A custom type whose constructors hold one and two vectors.
-}
type Shape
    = Point Vec2
    | Segment Vec2 Vec2


main : Program () () ()
main =
    Platform.worker
        { init = \_ -> ( report, Cmd.none )
        , update = \_ model -> ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }


{-| Logs the values that the expected output lists.
-}
report : ()
report =
    let
        _ = Debug.log "vec2" (Debug.toString (vec2 1 2))
        _ = Debug.log "vec3" (Debug.toString (vec3 1.5 -2.25 3))
        _ = Debug.log "vec4" (Debug.toString (vec4 1 2 3 4))
        _ = Debug.log "mat4" (Debug.toString (M4.makeTranslate3 7 8 9))
        _ = Debug.log "Just mat4" (Debug.toString (M4.inverse M4.identity))
        _ = Debug.log "Nothing" (Debug.toString (M4.inverse (M4.makeScale3 0 1 1)))
        _ = Debug.log "record" (Debug.toString { position = vec3 0.1 0.2 0.3, mass = 2 })
        _ = Debug.log "alias record" (Body (vec3 1 0 0) 5)
        _ = Debug.log "list" (Debug.toString [ vec2 1 2, vec2 3 4 ])
        _ = Debug.log "empty list" (List.filter (\v -> V2.getX v > 9) [ vec2 1 2 ])
        _ = Debug.log "tuple" ( vec2 1 2, vec3 3 4 5 )
        _ = Debug.log "custom" [ Point (vec2 0 1), Segment (vec2 1 2) (vec2 3 4) ]
        _ = Debug.log "special elements" (vec3 (0 / 0) (1 / 0) (-1 / 0))
        _ = Debug.log "negative zero" (vec2 -0 0)
        _ = Debug.log "large and small" (vec3 1.0e21 1.0e-7 123456789.125)
    in
    ()
