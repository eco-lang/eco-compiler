module LinearAlgebraVector4Test exposing (main)

{-| The functions of elm-explorations/linear-algebra's `Math.Vector4` give the same numbers as in
stock Elm, to the last digit.

Each is called on fixed inputs. Beyond ordinary values these include `normalize` of a zero vector
and `direction` between equal vectors (NaN), results that are 0 or -0 (told apart by logging
`1 / x`, so -0 shows as `-Infinity`), and huge and tiny magnitudes. The record of a Vec4 is checked
field by field, because natively its fields are laid out in the order w, x, y, z. The expected
output is stock Elm's.

-}

-- CHECK: vec4: { 0 = 1.5, 1 = -2.25, 2 = 3.125, 3 = 0.2 }
-- CHECK: getX: 1.5
-- CHECK: getY: -2.25
-- CHECK: getZ: 3.125
-- CHECK: getW: 0.2
-- CHECK: setX: { 0 = 7, 1 = -2.25, 2 = 3.125, 3 = 0.2 }
-- CHECK: setY: { 0 = 1.5, 1 = 7, 2 = 3.125, 3 = 0.2 }
-- CHECK: setZ: { 0 = 1.5, 1 = -2.25, 2 = 7, 3 = 0.2 }
-- CHECK: setW: { 0 = 1.5, 1 = -2.25, 2 = 3.125, 3 = 7 }
-- CHECK: toRecord: [1.5,-2.25,3.125,0.2]
-- CHECK: toRecord fields: [1,2,3,4]
-- CHECK: fromRecord: { 0 = 0.1, 1 = -0.2, 2 = 0.3, 3 = 0.4 }
-- CHECK: fromRecord w: 9
-- CHECK: add: { 0 = 1.6, 1 = -1.55, 2 = 2.825, 3 = 1.3 }
-- CHECK: sub: { 0 = 1.4, 1 = -2.95, 2 = 3.425, 3 = -0.9000000000000001 }
-- CHECK: negate: { 0 = -1.5, 1 = 2.25, 2 = -3.125, 3 = -0.2 }
-- CHECK: direction: { 0 = 0.2906396058203019, 1 = -0.6124191694070649, 2 = 0.7110290356675244, 3 = -0.18683974659876557 }
-- CHECK: length: 4.1374055880466925
-- CHECK: lengthSquared: 17.118125
-- CHECK: distance: 4.816962216999423
-- CHECK: distanceSquared: 23.203124999999996
-- CHECK: normalize: { 0 = 0.362546037143089, 1 = -0.5438190557146334, 2 = 0.755304244048102, 3 = 0.04833947161907853 }
-- CHECK: scale: { 0 = 0.44999999999999996, 1 = -0.6749999999999999, 2 = 0.9375, 3 = 0.06 }
-- CHECK: dot: -2.1424999999999996
-- CHECK: normalize zero: { 0 = NaN, 1 = NaN, 2 = NaN, 3 = NaN }
-- CHECK: direction a a: { 0 = NaN, 1 = NaN, 2 = NaN, 3 = NaN }
-- CHECK: 1/x of -0 + -0: -Infinity
-- CHECK: 1/x of 0 + -0: Infinity
-- CHECK: 1/x of -0 - 0: -Infinity
-- CHECK: 1/x of negate zero: -Infinity
-- CHECK: 1/x of scale -1 zero: -Infinity
-- CHECK: 1/x of dot -0s: -Infinity
-- CHECK: 1/x of setW -0: -Infinity
-- CHECK: length huge: Infinity
-- CHECK: lengthSquared tiny: 0
-- CHECK: normalize tiny: { 0 = NaN, 1 = NaN, 2 = NaN, 3 = Infinity }
-- CHECK: distance huge: Infinity

import Math.Vector4 as V4 exposing (Vec4, vec4)


{-| The main operand. Its first three elements are exact in binary and the last is not.
-}
a : Vec4
a =
    vec4 1.5 -2.25 3.125 0.2


{-| The second operand, with elements that are not exact in binary, so results show rounding.
-}
b : Vec4
b =
    vec4 0.1 0.7 -0.3 1.1


{-| The zero vector.
-}
zero : Vec4
zero =
    vec4 0 0 0 0


{-| A vector whose elements are all -0.
-}
negZero : Vec4
negZero =
    vec4 -0 -0 -0 -0


{-| Returns a Vec4 record's fields in the order x, y, z, w. The record itself is not printed,
because `Debug.toString` shows its fields in JavaScript's insertion order (x, y, z, w) under Elm
and in field-name order natively, which `test/eco-divergence/src/LinearAlgebraRecordOrderTest.elm`
covers.
-}
fields : { x : Float, y : Float, z : Float, w : Float } -> List Float
fields r =
    [ r.x, r.y, r.z, r.w ]


{-| Returns `1 / x`, which is `-Infinity` for -0 and `Infinity` for 0.
-}
inv : Float -> Float
inv x =
    1 / x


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
        r =
            V4.toRecord (vec4 1 2 3 4)

        _ = Debug.log "vec4" a
        _ = Debug.log "getX" (V4.getX a)
        _ = Debug.log "getY" (V4.getY a)
        _ = Debug.log "getZ" (V4.getZ a)
        _ = Debug.log "getW" (V4.getW a)
        _ = Debug.log "setX" (V4.setX 7 a)
        _ = Debug.log "setY" (V4.setY 7 a)
        _ = Debug.log "setZ" (V4.setZ 7 a)
        _ = Debug.log "setW" (V4.setW 7 a)
        _ = Debug.log "toRecord" (fields (V4.toRecord a))
        _ = Debug.log "toRecord fields" (fields r)
        _ = Debug.log "fromRecord" (V4.fromRecord { x = 0.1, y = -0.2, z = 0.3, w = 0.4 })
        _ = Debug.log "fromRecord w" (V4.getW (V4.fromRecord { w = 9, x = 1, y = 2, z = 3 }))
        _ = Debug.log "add" (V4.add a b)
        _ = Debug.log "sub" (V4.sub a b)
        _ = Debug.log "negate" (V4.negate a)
        _ = Debug.log "direction" (V4.direction a b)
        _ = Debug.log "length" (V4.length a)
        _ = Debug.log "lengthSquared" (V4.lengthSquared a)
        _ = Debug.log "distance" (V4.distance a b)
        _ = Debug.log "distanceSquared" (V4.distanceSquared a b)
        _ = Debug.log "normalize" (V4.normalize a)
        _ = Debug.log "scale" (V4.scale 0.3 a)
        _ = Debug.log "dot" (V4.dot a b)
        _ = Debug.log "normalize zero" (V4.normalize zero)
        _ = Debug.log "direction a a" (V4.direction a a)
        _ = Debug.log "1/x of -0 + -0" (inv (V4.getW (V4.add negZero negZero)))
        _ = Debug.log "1/x of 0 + -0" (inv (V4.getW (V4.add zero negZero)))
        _ = Debug.log "1/x of -0 - 0" (inv (V4.getZ (V4.sub negZero zero)))
        _ = Debug.log "1/x of negate zero" (inv (V4.getW (V4.negate zero)))
        _ = Debug.log "1/x of scale -1 zero" (inv (V4.getX (V4.scale -1 zero)))
        _ = Debug.log "1/x of dot -0s" (inv (V4.dot negZero (vec4 1 1 1 1)))
        _ = Debug.log "1/x of setW -0" (inv (V4.getW (V4.setW -0 a)))
        _ = Debug.log "length huge" (V4.length (vec4 1.0e200 1.0e200 1.0e200 1.0e200))
        _ = Debug.log "lengthSquared tiny" (V4.lengthSquared (vec4 1.0e-200 1.0e-200 1.0e-200 1.0e-200))
        _ = Debug.log "normalize tiny" (V4.normalize (vec4 0 0 0 1.0e-300))
        _ = Debug.log "distance huge" (V4.distance (vec4 0 0 0 1.0e308) (vec4 0 0 0 -1.0e308))
    in
    ()
