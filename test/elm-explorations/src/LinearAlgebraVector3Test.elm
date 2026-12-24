module LinearAlgebraVector3Test exposing (main)

{-| The functions of elm-explorations/linear-algebra's `Math.Vector3` give the same numbers as in
stock Elm, to the last digit.

Each is called on fixed inputs. Beyond ordinary values these include `normalize` of a zero vector
and `direction` between equal vectors (NaN), results that are 0 or -0 (told apart by logging
`1 / x`, so -0 shows as `-Infinity`), and huge and tiny magnitudes.

The package defines `i`, `j` and `k` as `Elm.Kernel.MJS.v3 1 0 0` and so on: integer literals
passed straight to a kernel of type `Float -> Float -> Float -> Vec3`. They must reach it as
Floats, which the first checks establish.

The expected output is stock Elm's.

-}

-- CHECK: i getX == 1: True
-- CHECK: i: "{ 0 = 1, 1 = 0, 2 = 0 }"
-- CHECK: j: "{ 0 = 0, 1 = 1, 2 = 0 }"
-- CHECK: k: "{ 0 = 0, 1 = 0, 2 = 1 }"
-- CHECK: k record: { x = 0, y = 0, z = 1 }
-- CHECK: i + j + k: { 0 = 1, 1 = 1, 2 = 1 }
-- CHECK: vec3: { 0 = 1.5, 1 = -2.25, 2 = 3.125 }
-- CHECK: getX: 1.5
-- CHECK: getY: -2.25
-- CHECK: getZ: 3.125
-- CHECK: setX: { 0 = 7, 1 = -2.25, 2 = 3.125 }
-- CHECK: setY: { 0 = 1.5, 1 = 7, 2 = 3.125 }
-- CHECK: setZ: { 0 = 1.5, 1 = -2.25, 2 = 7 }
-- CHECK: toRecord: { x = 1.5, y = -2.25, z = 3.125 }
-- CHECK: fromRecord: { 0 = 0.1, 1 = -0.2, 2 = 0.3 }
-- CHECK: add: { 0 = 1.6, 1 = -1.55, 2 = 2.825 }
-- CHECK: sub: { 0 = 1.4, 1 = -2.95, 2 = 3.425 }
-- CHECK: negate: { 0 = -1.5, 1 = 2.25, 2 = -3.125 }
-- CHECK: direction: { 0 = 0.29584939363424667, 1 = -0.6233969365864485, 2 = 0.7237744094266392 }
-- CHECK: length: 4.132568813704135
-- CHECK: lengthSquared: 17.078125
-- CHECK: distance: 4.732137466304207
-- CHECK: distanceSquared: 22.393124999999998
-- CHECK: normalize: { 0 = 0.3629703624113421, 1 = -0.5444555436170132, 2 = 0.7561882550236294 }
-- CHECK: scale: { 0 = 0.44999999999999996, 1 = -0.6749999999999999, 2 = 0.9375 }
-- CHECK: dot: -2.3625
-- CHECK: cross: { 0 = -1.5125000000000002, 1 = 0.7625, 2 = 1.275 }
-- CHECK: cross i j: { 0 = 0, 1 = 0, 2 = 1 }
-- CHECK: normalize zero: { 0 = NaN, 1 = NaN, 2 = NaN }
-- CHECK: direction a a: { 0 = NaN, 1 = NaN, 2 = NaN }
-- CHECK: 1/x of -0 + -0: -Infinity
-- CHECK: 1/x of 0 + -0: Infinity
-- CHECK: 1/x of -0 - 0: -Infinity
-- CHECK: 1/x of negate zero: -Infinity
-- CHECK: 1/x of scale -1 zero: -Infinity
-- CHECK: 1/x of dot -0s: -Infinity
-- CHECK: 1/x of setY -0: -Infinity
-- CHECK: 1/x of cross -0: -Infinity
-- CHECK: length huge: Infinity
-- CHECK: lengthSquared tiny: 0
-- CHECK: normalize tiny: { 0 = Infinity, 1 = NaN, 2 = NaN }
-- CHECK: normalize huge: { 0 = 0, 1 = 0, 2 = 0 }
-- CHECK: scale huge: { 0 = Infinity, 1 = -Infinity, 2 = 5e+307 }
-- CHECK: distance huge: Infinity
-- CHECK: add max: { 0 = 1.7976931348623157e+308, 1 = 1e-323, 2 = 0 }

import Math.Vector3 as V3 exposing (Vec3, vec3)


{-| The main operand, with elements that are exact in binary.
-}
a : Vec3
a =
    vec3 1.5 -2.25 3.125


{-| The second operand, with elements that are not exact in binary, so results show rounding.
-}
b : Vec3
b =
    vec3 0.1 0.7 -0.3


{-| The zero vector.
-}
zero : Vec3
zero =
    vec3 0 0 0


{-| A vector whose elements are all -0.
-}
negZero : Vec3
negZero =
    vec3 -0 -0 -0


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
        _ = Debug.log "i getX == 1" (V3.getX V3.i == 1)
        _ = Debug.log "i" (Debug.toString V3.i)
        _ = Debug.log "j" (Debug.toString V3.j)
        _ = Debug.log "k" (Debug.toString V3.k)
        _ = Debug.log "k record" (V3.toRecord V3.k)
        _ = Debug.log "i + j + k" (V3.add V3.i (V3.add V3.j V3.k))
        _ = Debug.log "vec3" a
        _ = Debug.log "getX" (V3.getX a)
        _ = Debug.log "getY" (V3.getY a)
        _ = Debug.log "getZ" (V3.getZ a)
        _ = Debug.log "setX" (V3.setX 7 a)
        _ = Debug.log "setY" (V3.setY 7 a)
        _ = Debug.log "setZ" (V3.setZ 7 a)
        _ = Debug.log "toRecord" (V3.toRecord a)
        _ = Debug.log "fromRecord" (V3.fromRecord { x = 0.1, y = -0.2, z = 0.3 })
        _ = Debug.log "add" (V3.add a b)
        _ = Debug.log "sub" (V3.sub a b)
        _ = Debug.log "negate" (V3.negate a)
        _ = Debug.log "direction" (V3.direction a b)
        _ = Debug.log "length" (V3.length a)
        _ = Debug.log "lengthSquared" (V3.lengthSquared a)
        _ = Debug.log "distance" (V3.distance a b)
        _ = Debug.log "distanceSquared" (V3.distanceSquared a b)
        _ = Debug.log "normalize" (V3.normalize a)
        _ = Debug.log "scale" (V3.scale 0.3 a)
        _ = Debug.log "dot" (V3.dot a b)
        _ = Debug.log "cross" (V3.cross a b)
        _ = Debug.log "cross i j" (V3.cross V3.i V3.j)
        _ = Debug.log "normalize zero" (V3.normalize zero)
        _ = Debug.log "direction a a" (V3.direction a a)
        _ = Debug.log "1/x of -0 + -0" (inv (V3.getX (V3.add negZero negZero)))
        _ = Debug.log "1/x of 0 + -0" (inv (V3.getX (V3.add zero negZero)))
        _ = Debug.log "1/x of -0 - 0" (inv (V3.getY (V3.sub negZero zero)))
        _ = Debug.log "1/x of negate zero" (inv (V3.getZ (V3.negate zero)))
        _ = Debug.log "1/x of scale -1 zero" (inv (V3.getX (V3.scale -1 zero)))
        _ = Debug.log "1/x of dot -0s" (inv (V3.dot negZero (vec3 1 1 1)))
        _ = Debug.log "1/x of setY -0" (inv (V3.getY (V3.setY -0 a)))
        _ = Debug.log "1/x of cross -0" (inv (V3.getZ (V3.cross (vec3 -0 0 0) (vec3 0 1 0))))
        _ = Debug.log "length huge" (V3.length (vec3 1.0e200 1.0e200 1.0e200))
        _ = Debug.log "lengthSquared tiny" (V3.lengthSquared (vec3 1.0e-200 1.0e-200 1.0e-200))
        _ = Debug.log "normalize tiny" (V3.normalize (vec3 1.0e-300 0 0))
        _ = Debug.log "normalize huge" (V3.normalize (vec3 1.0e300 1.0e300 0))
        _ = Debug.log "scale huge" (V3.scale 1.0e308 (vec3 10 -10 0.5))
        _ = Debug.log "distance huge" (V3.distance (vec3 1.0e308 0 0) (vec3 -1.0e308 0 0))
        _ = Debug.log "add max" (V3.add (vec3 1.7976931348623157e308 5.0e-324 0) (vec3 1 5.0e-324 0))
    in
    ()
