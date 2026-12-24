module LinearAlgebraTrigTest exposing (main)

{-| The three functions of elm-explorations/linear-algebra that call tan, sin or cos:
`Math.Matrix4.makePerspective`, `makeRotate` and `rotate`.

Natively and on the JVM they use the platform's library, as `Basics.tan`, `sin` and `cos` do, so
they may differ from node in the last bit. Every number is therefore printed rounded to 12 decimal
places. The expected output is stock Elm's.

-}

-- CHECK: makePerspective: [1.811112950017,0,0,0,0,2.414213562373,0,0,0,0,-1.002002002002,-1,0,0,-0.2002002002,0]
-- CHECK: makePerspective 90: [1,0,0,0,0,1,0,0,0,0,-1.222222222222,-1,0,0,-2.222222222222,0]
-- CHECK: makeRotate: [0.79582363745,0.440677673519,0.415292578958,0,-0.533622024016,0.834550450157,0.137014895641,0,-0.286203203268,-0.330648959176,0.899310286962,0,0,0,0,1]
-- CHECK: makeRotate z quarter: [0,1,0,0,-1,0,0,0,0,0,1,0,0,0,0,1]
-- CHECK: rotate: [1.650946098989,1.179857815661,0.256037999815,0.013949534012,-0.565267670307,1.459812972004,1.235938666455,-0.173038956886,-1.343446850136,-0.489266411674,2.250977599936,0.186716174716,1.2,-3.4,0.8,1]
-- CHECK: rotate identity: [0.279914102716,0.463240691116,0.84086631351,0,-0.289426853841,0.875847259089,-0.386165346739,0,-0.915357958056,-0.135276165087,0.379236295445,0,0,0,0,1]
-- CHECK: transform by rotate: -1

import Math.Matrix4 as M4 exposing (Mat4)
import Math.Vector3 as V3 exposing (vec3)


{-| Rounds to 12 decimal places.
-}
round12 : Float -> Float
round12 x =
    toFloat (round (x * 1.0e12)) / 1.0e12


{-| Returns the 16 elements of `mat` in column-major order, each rounded by `round12`.
-}
elements : Mat4 -> List Float
elements mat =
    let
        r =
            M4.toRecord mat
    in
    List.map round12 [ r.m11, r.m21, r.m31, r.m41, r.m12, r.m22, r.m32, r.m42, r.m13, r.m23, r.m33, r.m43, r.m14, r.m24, r.m34, r.m44 ]


{-| A matrix with no zero element, for `rotate` to act on.
-}
m : Mat4
m =
    M4.fromRecord
        { m11 = 2, m21 = 0.3, m31 = -1.1, m41 = 0.05
        , m12 = 0.7, m22 = 1.9, m32 = 0.4, m42 = -0.2
        , m13 = -0.6, m23 = 0.25, m33 = 2.3, m43 = 0.15
        , m14 = 1.2, m24 = -3.4, m34 = 0.8, m44 = 1
        }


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
        _ = Debug.log "makePerspective" (elements (M4.makePerspective 45 1.333 0.1 100))
        _ = Debug.log "makePerspective 90" (elements (M4.makePerspective 90 1 1 10))
        _ = Debug.log "makeRotate" (elements (M4.makeRotate 0.7 (vec3 1.5 -2.25 3.125)))
        _ = Debug.log "makeRotate z quarter" (elements (M4.makeRotate (pi / 2) (vec3 0 0 1)))
        _ = Debug.log "rotate" (elements (M4.rotate 0.7 (vec3 1.5 -2.25 3.125) m))
        _ = Debug.log "rotate identity" (elements (M4.rotate -1.3 (vec3 0.1 0.7 -0.3) M4.identity))
        _ = Debug.log "transform by rotate" (M4.transform (M4.makeRotate pi (vec3 0 1 0)) (vec3 1 0 0) |> V3.toRecord |> .x |> round12)
    in
    ()
