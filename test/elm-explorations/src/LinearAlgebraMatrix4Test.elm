module LinearAlgebraMatrix4Test exposing (main)

{-| The functions of elm-explorations/linear-algebra's `Math.Matrix4` give the same numbers as in
stock Elm, to the last digit. The three that call sin, cos or tan are left to
`LinearAlgebraTrigTest`.

It calls `identity`, `mul`, `mulAffine`, `transpose`, `inverse` (`Just`, and `Nothing` for a
singular matrix and for one whose determinant is -0), `inverseOrthonormal`, the make, scale and
translate families, `makeLookAt`, `makeBasis`, `transform`, and the `toRecord`/`fromRecord` round
trip. The last two checks log `1 / x`, which shows whether an element is -0.

A Mat4 prints as its 16 numbers in column-major order (`{ 0 = m11, 1 = m21, ... }`). The expected
output is stock Elm's.

-}

-- CHECK: identity: { 0 = 1, 1 = 0, 2 = 0, 3 = 0, 4 = 0, 5 = 1, 6 = 0, 7 = 0, 8 = 0, 9 = 0, 10 = 1, 11 = 0, 12 = 0, 13 = 0, 14 = 0, 15 = 1 }
-- CHECK: fromRecord: { 0 = 2, 1 = 0.3, 2 = -1.1, 3 = 0.05, 4 = 0.7, 5 = 1.9, 6 = 0.4, 7 = -0.2, 8 = -0.6, 9 = 0.25, 10 = 2.3, 11 = 0.15, 12 = 1.2, 13 = -3.4, 14 = 0.8, 15 = 1 }
-- CHECK: toRecord: [2,0.7,-0.6,1.2,0.3,1.9,0.25,-3.4,-1.1,0.4,2.3,0.8,0.05,-0.2,0.15,1]
-- CHECK: round trip: True
-- CHECK: mul: { 0 = 1.532, 1 = 0.16250000000000003, 2 = -0.271, 3 = 0.1145, 4 = 1.5899999999999999, 5 = 1.9749999999999999, 6 = -1.39, 7 = -0.315, 8 = 0.54, 9 = 1.5999999999999999, 10 = 2.735, 11 = 0.09750000000000002, 12 = -5.134999999999999, 13 = -1.9500000000000002, 14 = 10.98, 15 = 1.19 }
-- CHECK: mul identity: True
-- CHECK: mulAffine: { 0 = 1.532, 1 = 0.16250000000000003, 2 = -0.271, 3 = 0, 4 = 1.5899999999999999, 5 = 1.9749999999999999, 6 = -1.39, 7 = 0, 8 = 0.54, 9 = 1.5999999999999999, 10 = 2.735, 11 = 0, 12 = -5.134999999999999, 13 = -1.9500000000000002, 14 = 10.98, 15 = 1 }
-- CHECK: transpose: { 0 = 2, 1 = 0.7, 2 = -0.6, 3 = 1.2, 4 = 0.3, 5 = 1.9, 6 = 0.25, 7 = -3.4, 8 = -1.1, 9 = 0.4, 10 = 2.3, 11 = 0.8, 12 = 0.05, 13 = -0.2, 14 = 0.15, 15 = 1 }
-- CHECK: inverse: Just { 0 = 1.7641948985232576, 1 = -1.4933270157150766, 2 = 1.3061675748242922, 3 = -0.582800284292822, 4 = -1.9631998736476362, 5 = 2.637605622680251, 6 = -1.704177525073049, 7 = 0.8813077469793895, 8 = 1.3156440022111673, 9 = -1.4538419016030968, 10 = 1.5201768933112227, 11 = -0.5845771144278612, 12 = -9.844428650398806, 13 = 11.922925057253423, 14 = -8.577746189686493, 15 = 5.1634683724235995 }
-- CHECK: inverse identity: Just { 0 = 1, 1 = 0, 2 = 0, 3 = 0, 4 = 0, 5 = 1, 6 = 0, 7 = 0, 8 = 0, 9 = 0, 10 = 1, 11 = 0, 12 = 0, 13 = 0, 14 = 0, 15 = 1 }
-- CHECK: inverse singular: Nothing
-- CHECK: inverse det -0: Nothing
-- CHECK: inverse NaN: Just { 0 = NaN, 1 = NaN, 2 = NaN, 3 = NaN, 4 = NaN, 5 = NaN, 6 = NaN, 7 = NaN, 8 = NaN, 9 = NaN, 10 = NaN, 11 = NaN, 12 = NaN, 13 = NaN, 14 = NaN, 15 = NaN }
-- CHECK: inverseOrthonormal: { 0 = 2, 1 = 0.7, 2 = -0.6, 3 = 0, 4 = 0.3, 5 = 1.9, 6 = 0.25, 7 = 0, 8 = -1.1, 9 = 0.4, 10 = 2.3, 11 = 0, 12 = -0.4999999999999998, 13 = 5.3, 14 = -0.27, 15 = 1 }
-- CHECK: inverseOrthonormal translate: { 0 = 1, 1 = 0, 2 = 0, 3 = 0, 4 = 0, 5 = 1, 6 = 0, 7 = 0, 8 = 0, 9 = 0, 10 = 1, 11 = 0, 12 = -1, 13 = -2, 14 = -3, 15 = 1 }
-- CHECK: makeFrustum: { 0 = 0.41666666666666663, 1 = 0, 2 = 0, 3 = 0, 4 = 0, 5 = 0.625, 6 = 0, 7 = 0, 8 = 0.0833333333333333, 9 = 0.12500000000000003, 10 = -1.0100250626566416, 11 = -1, 12 = 0, 13 = 0, 14 = -1.005012531328321, 15 = 0 }
-- CHECK: makeOrtho: { 0 = 0.8333333333333333, 1 = 0, 2 = 0, 3 = 0, 4 = 0, 5 = 1.25, 6 = 0, 7 = 0, 8 = 0, 9 = 0, 10 = -0.020050125313283207, 11 = 0, 12 = -0.0833333333333333, 13 = -0.12500000000000003, 14 = -1.0100250626566416, 15 = 1 }
-- CHECK: makeOrtho2D: { 0 = 0.8333333333333333, 1 = 0, 2 = 0, 3 = 0, 4 = 0, 5 = 1.25, 6 = 0, 7 = 0, 8 = 0, 9 = 0, 10 = -1, 11 = 0, 12 = -0.0833333333333333, 13 = -0.12500000000000003, 14 = 0, 15 = 1 }
-- CHECK: makeScale3: { 0 = 0.7, 1 = 0, 2 = 0, 3 = 0, 4 = 0, 5 = -1.3, 6 = 0, 7 = 0, 8 = 0, 9 = 0, 10 = 2.9, 11 = 0, 12 = 0, 13 = 0, 14 = 0, 15 = 1 }
-- CHECK: makeScale: { 0 = 1.5, 1 = 0, 2 = 0, 3 = 0, 4 = 0, 5 = -2.25, 6 = 0, 7 = 0, 8 = 0, 9 = 0, 10 = 3.125, 11 = 0, 12 = 0, 13 = 0, 14 = 0, 15 = 1 }
-- CHECK: scale3: { 0 = 1.4, 1 = 0.21, 2 = -0.77, 3 = 0.034999999999999996, 4 = -0.9099999999999999, 5 = -2.4699999999999998, 6 = -0.52, 7 = 0.26, 8 = -1.74, 9 = 0.725, 10 = 6.669999999999999, 11 = 0.435, 12 = 1.2, 13 = -3.4, 14 = 0.8, 15 = 1 }
-- CHECK: scale: { 0 = 3, 1 = 0.44999999999999996, 2 = -1.6500000000000001, 3 = 0.07500000000000001, 4 = -1.575, 5 = -4.2749999999999995, 6 = -0.9, 7 = 0.45, 8 = -1.875, 9 = 0.78125, 10 = 7.187499999999999, 11 = 0.46875, 12 = 1.2, 13 = -3.4, 14 = 0.8, 15 = 1 }
-- CHECK: makeTranslate3: { 0 = 1, 1 = 0, 2 = 0, 3 = 0, 4 = 0, 5 = 1, 6 = 0, 7 = 0, 8 = 0, 9 = 0, 10 = 1, 11 = 0, 12 = 0.7, 13 = -1.3, 14 = 2.9, 15 = 1 }
-- CHECK: makeTranslate: { 0 = 1, 1 = 0, 2 = 0, 3 = 0, 4 = 0, 5 = 1, 6 = 0, 7 = 0, 8 = 0, 9 = 0, 10 = 1, 11 = 0, 12 = 1.5, 13 = -2.25, 14 = 3.125, 15 = 1 }
-- CHECK: translate3: { 0 = 2, 1 = 0.3, 2 = -1.1, 3 = 0.05, 4 = 0.7, 5 = 1.9, 6 = 0.4, 7 = -0.2, 8 = -0.6, 9 = 0.25, 10 = 2.3, 11 = 0.15, 12 = -0.050000000000000044, 13 = -4.935, 14 = 6.179999999999999, 15 = 1.73 }
-- CHECK: translate: { 0 = 2, 1 = 0.3, 2 = -1.1, 3 = 0.05, 4 = 0.7, 5 = 1.9, 6 = 0.4, 7 = -0.2, 8 = -0.6, 9 = 0.25, 10 = 2.3, 11 = 0.15, 12 = 0.75, 13 = -6.44375, 14 = 5.437499999999999, 15 = 1.99375 }
-- CHECK: makeLookAt: { 0 = 0.874495030878884, 1 = 0.38435865705664607, 2 = 0.29584939363424667, 3 = 0, 4 = -0.12811822360994402, 5 = 0.7713377860792663, 6 = -0.6233969365864485, 7 = 0, 8 = -0.4678078256583277, 9 = 0.5072538245414691, 10 = 0.7237744094266392, 11 = 0, 12 = -0.1381090942584262, 13 = -0.42619616859871057, 14 = -4.108212227229127, 15 = 1 }
-- CHECK: makeBasis: { 0 = 1.5, 1 = -2.25, 2 = 3.125, 3 = 0, 4 = 0.1, 5 = 0.7, 6 = -0.3, 7 = 0, 8 = 0.2, 9 = 1, 10 = 0.1, 11 = 0, 12 = 0, 13 = 0, 14 = 0, 15 = 1 }
-- CHECK: transform: { 0 = 0.3761755485893417, 1 = -3.231974921630094, 2 = 2.727272727272727 }
-- CHECK: transform translate: { 0 = 2.5, 1 = -0.25, 2 = 6.125 }
-- CHECK: transform by negZeroDet: { 0 = 1, 1 = 1, 2 = 1 }
-- CHECK: 1/x of makeScale3 -0: -Infinity
-- CHECK: 1/x of transpose -0: -Infinity

import Math.Matrix4 as M4 exposing (Mat4)
import Math.Vector3 as V3 exposing (vec3)


{-| An invertible matrix with no zero element. It is neither orthonormal nor affine, as its bottom
row is not 0 0 0 1, so `mulAffine` and `inverseOrthonormal` are checked by their formulas on it.
-}
m : Mat4
m =
    M4.fromRecord
        { m11 = 2, m21 = 0.3, m31 = -1.1, m41 = 0.05
        , m12 = 0.7, m22 = 1.9, m32 = 0.4, m42 = -0.2
        , m13 = -0.6, m23 = 0.25, m33 = 2.3, m43 = 0.15
        , m14 = 1.2, m24 = -3.4, m34 = 0.8, m44 = 1
        }


{-| An affine matrix, the right operand where `m` is multiplied by another matrix.
-}
n : Mat4
n =
    M4.fromRecord
        { m11 = 0.9, m21 = -0.1, m31 = 0.33, m41 = 0
        , m12 = 0.2, m22 = 1.1, m32 = -0.7, m42 = 0
        , m13 = 0.45, m23 = 0.6, m33 = 1.3, m43 = 0
        , m14 = -2.5, m24 = 0.75, m34 = 3.1, m44 = 1
        }


{-| A matrix whose second column is twice its first, so it has no inverse.
-}
singular : Mat4
singular =
    M4.fromRecord
        { m11 = 1, m21 = 2, m31 = 3, m41 = 4
        , m12 = 2, m22 = 4, m32 = 6, m42 = 8
        , m13 = 0.5, m23 = 0.25, m33 = 0.125, m43 = 1
        , m14 = 3, m24 = 1, m34 = 4, m44 = 1
        }


{-| A matrix whose determinant comes out as -0 (`-1 * 0 + -1 * 0 + ...`): `inverse` gives
`Nothing`, since `-0 === 0`.
-}
negZeroDet : Mat4
negZeroDet =
    M4.fromRecord
        { m11 = -1, m21 = -1, m31 = -1, m41 = -1
        , m12 = 0, m22 = 0, m32 = 0, m42 = 0
        , m13 = 0, m23 = 0, m33 = 0, m43 = 0
        , m14 = 0, m24 = 0, m34 = 0, m44 = 0
        }


{-| A vector for the functions that take one, with elements that are exact in binary.
-}
a : V3.Vec3
a =
    vec3 1.5 -2.25 3.125


{-| A second vector, not parallel to `a`.
-}
b : V3.Vec3
b =
    vec3 0.1 0.7 -0.3


{-| A third vector: the up direction for `makeLookAt` and the third axis for `makeBasis`.
-}
c : V3.Vec3
c =
    vec3 0.2 1 0.1


{-| Returns the 16 fields of a Mat4's record in row-major order (m11, m12, ..., m44). The record
itself is not printed, because `Debug.toString` shows its fields in JavaScript's insertion order
under Elm and in field-name order natively, which
`test/eco-divergence/src/LinearAlgebraRecordOrderTest.elm` covers.
-}
rowMajor : Mat4 -> List Float
rowMajor mat =
    let
        r =
            M4.toRecord mat
    in
    [ r.m11, r.m12, r.m13, r.m14, r.m21, r.m22, r.m23, r.m24, r.m31, r.m32, r.m33, r.m34, r.m41, r.m42, r.m43, r.m44 ]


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
        _ = Debug.log "identity" M4.identity
        _ = Debug.log "fromRecord" m
        _ = Debug.log "toRecord" (rowMajor m)
        _ = Debug.log "round trip" (M4.fromRecord (M4.toRecord n) == n)
        _ = Debug.log "mul" (M4.mul m n)
        _ = Debug.log "mul identity" (M4.mul M4.identity m == m)
        _ = Debug.log "mulAffine" (M4.mulAffine m n)
        _ = Debug.log "transpose" (M4.transpose m)
        _ = Debug.log "inverse" (M4.inverse m)
        _ = Debug.log "inverse identity" (M4.inverse M4.identity)
        _ = Debug.log "inverse singular" (M4.inverse singular)
        _ = Debug.log "inverse det -0" (M4.inverse negZeroDet)
        _ = Debug.log "inverse NaN" (M4.inverse (M4.makeScale3 (0 / 0) 1 1))
        _ = Debug.log "inverseOrthonormal" (M4.inverseOrthonormal m)
        _ = Debug.log "inverseOrthonormal translate" (M4.inverseOrthonormal (M4.makeTranslate3 1 2 3))
        _ = Debug.log "makeFrustum" (M4.makeFrustum -1.1 1.3 -0.7 0.9 0.5 100.25)
        _ = Debug.log "makeOrtho" (M4.makeOrtho -1.1 1.3 -0.7 0.9 0.5 100.25)
        _ = Debug.log "makeOrtho2D" (M4.makeOrtho2D -1.1 1.3 -0.7 0.9)
        _ = Debug.log "makeScale3" (M4.makeScale3 0.7 -1.3 2.9)
        _ = Debug.log "makeScale" (M4.makeScale a)
        _ = Debug.log "scale3" (M4.scale3 0.7 -1.3 2.9 m)
        _ = Debug.log "scale" (M4.scale a m)
        _ = Debug.log "makeTranslate3" (M4.makeTranslate3 0.7 -1.3 2.9)
        _ = Debug.log "makeTranslate" (M4.makeTranslate a)
        _ = Debug.log "translate3" (M4.translate3 0.7 -1.3 2.9 m)
        _ = Debug.log "translate" (M4.translate a m)
        _ = Debug.log "makeLookAt" (M4.makeLookAt a b c)
        _ = Debug.log "makeBasis" (M4.makeBasis a b c)
        _ = Debug.log "transform" (M4.transform m a)
        _ = Debug.log "transform translate" (M4.transform (M4.makeTranslate3 1 2 3) a)
        _ = Debug.log "transform by negZeroDet" (M4.transform negZeroDet a)
        _ = Debug.log "1/x of makeScale3 -0" (1 / (M4.toRecord (M4.makeScale3 -0 1 1)).m11)
        _ = Debug.log "1/x of transpose -0" (1 / (M4.toRecord (M4.transpose (M4.makeTranslate3 -0 0 0))).m41)
    in
    ()
