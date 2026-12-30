module LinearAlgebraVector2Test exposing (main)

{-| The functions of elm-explorations/linear-algebra's `Math.Vector2` give the same numbers as in
stock Elm, to the last digit.

Each is called on fixed inputs. Beyond ordinary values these include `normalize` of a zero vector
and `direction` between equal vectors (NaN), results that are 0 or -0 (told apart by logging
`1 / x`, so -0 shows as `-Infinity`), and huge and tiny magnitudes. The expected output is stock
Elm's.

-}

-- CHECK: vec2: { 0 = 1.5, 1 = -2.25 }
-- CHECK: vec2 of Ints: { 0 = 3, 1 = -4 }
-- CHECK: getX: 1.5
-- CHECK: getY: -2.25
-- CHECK: setX: { 0 = 7, 1 = -2.25 }
-- CHECK: setY: { 0 = 1.5, 1 = 7 }
-- CHECK: toRecord: { x = 1.5, y = -2.25 }
-- CHECK: fromRecord: { 0 = 0.1, 1 = -0.2 }
-- CHECK: round trip: { x = 1.5, y = -2.25 }
-- CHECK: add: { 0 = 1.6, 1 = -1.55 }
-- CHECK: sub: { 0 = 1.4, 1 = -2.95 }
-- CHECK: negate: { 0 = -1.5, 1 = 2.25 }
-- CHECK: direction: { 0 = 0.42874445231714836, 1 = -0.9034258102397056 }
-- CHECK: length: 2.704163456597992
-- CHECK: lengthSquared: 7.3125
-- CHECK: distance: 3.2653483734511393
-- CHECK: distanceSquared: 10.6625
-- CHECK: normalize: { 0 = 0.5547001962252291, 1 = -0.8320502943378436 }
-- CHECK: length of normalize: 1
-- CHECK: scale: { 0 = 0.44999999999999996, 1 = -0.6749999999999999 }
-- CHECK: dot: -1.4249999999999998
-- CHECK: normalize zero: { 0 = NaN, 1 = NaN }
-- CHECK: direction a a: { 0 = NaN, 1 = NaN }
-- CHECK: 1/x of -0 + -0: -Infinity
-- CHECK: 1/x of 0 + -0: Infinity
-- CHECK: 1/x of -0 - 0: -Infinity
-- CHECK: 1/x of negate zero: -Infinity
-- CHECK: 1/x of scale -1 zero: -Infinity
-- CHECK: 1/x of dot -0s: -Infinity
-- CHECK: 1/x of fromRecord -0: -Infinity
-- CHECK: toRecord -0: { x = 0, y = 0 }
-- CHECK: length huge: Infinity
-- CHECK: lengthSquared tiny: 0
-- CHECK: normalize tiny: { 0 = Infinity, 1 = NaN }
-- CHECK: distanceSquared huge: Infinity
-- CHECK: dot subnormal: 5e-324

import Math.Vector2 as V2 exposing (Vec2, vec2)


{-| The main operand, with elements that are exact in binary.
-}
a : Vec2
a =
    vec2 1.5 -2.25


{-| The second operand, with elements that are not exact in binary, so results show rounding.
-}
b : Vec2
b =
    vec2 0.1 0.7


{-| The zero vector.
-}
zero : Vec2
zero =
    vec2 0 0


{-| A vector whose elements are all -0.
-}
negZero : Vec2
negZero =
    vec2 -0 -0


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
        _ = Debug.log "vec2" a
        _ = Debug.log "vec2 of Ints" (vec2 3 -4)
        _ = Debug.log "getX" (V2.getX a)
        _ = Debug.log "getY" (V2.getY a)
        _ = Debug.log "setX" (V2.setX 7 a)
        _ = Debug.log "setY" (V2.setY 7 a)
        _ = Debug.log "toRecord" (V2.toRecord a)
        _ = Debug.log "fromRecord" (V2.fromRecord { x = 0.1, y = -0.2 })
        _ = Debug.log "round trip" (V2.toRecord (V2.fromRecord (V2.toRecord a)))
        _ = Debug.log "add" (V2.add a b)
        _ = Debug.log "sub" (V2.sub a b)
        _ = Debug.log "negate" (V2.negate a)
        _ = Debug.log "direction" (V2.direction a b)
        _ = Debug.log "length" (V2.length a)
        _ = Debug.log "lengthSquared" (V2.lengthSquared a)
        _ = Debug.log "distance" (V2.distance a b)
        _ = Debug.log "distanceSquared" (V2.distanceSquared a b)
        _ = Debug.log "normalize" (V2.normalize a)
        _ = Debug.log "length of normalize" (V2.length (V2.normalize (vec2 3 4)))
        _ = Debug.log "scale" (V2.scale 0.3 a)
        _ = Debug.log "dot" (V2.dot a b)
        _ = Debug.log "normalize zero" (V2.normalize zero)
        _ = Debug.log "direction a a" (V2.direction a a)
        _ = Debug.log "1/x of -0 + -0" (inv (V2.getX (V2.add negZero negZero)))
        _ = Debug.log "1/x of 0 + -0" (inv (V2.getX (V2.add zero negZero)))
        _ = Debug.log "1/x of -0 - 0" (inv (V2.getY (V2.sub negZero zero)))
        _ = Debug.log "1/x of negate zero" (inv (V2.getX (V2.negate zero)))
        _ = Debug.log "1/x of scale -1 zero" (inv (V2.getY (V2.scale -1 zero)))
        _ = Debug.log "1/x of dot -0s" (inv (V2.dot negZero (vec2 1 1)))
        _ = Debug.log "1/x of fromRecord -0" (inv (V2.getX (V2.fromRecord { x = -0, y = 0 })))
        _ = Debug.log "toRecord -0" (V2.toRecord negZero)
        _ = Debug.log "length huge" (V2.length (vec2 1.0e200 1.0e200))
        _ = Debug.log "lengthSquared tiny" (V2.lengthSquared (vec2 1.0e-200 1.0e-200))
        _ = Debug.log "normalize tiny" (V2.normalize (vec2 1.0e-300 0))
        _ = Debug.log "distanceSquared huge" (V2.distanceSquared (vec2 1.0e154 0) (vec2 -1.0e154 0))
        _ = Debug.log "dot subnormal" (V2.dot (vec2 5.0e-324 1) (vec2 0.5 5.0e-324))
    in
    ()
